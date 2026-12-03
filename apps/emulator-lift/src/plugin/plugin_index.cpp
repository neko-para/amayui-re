// emulator-lift · 随包插件清单的**唯一实现**（唯一 include nlohmann 的 TU）
//
// ★ 头 `plugin_index.h` 是 nlohmann-free；pure CTest `plugin-index` 只驱动头里的函数。
// ★ 这里**不执行**任何脚本、不创建 `PluginHost`、不读 `--plugin` 的搜索根：
//   本 TU 只回答四件事：清单文本合不合法 / 条目对应的文件在不在且 sha 对不对 /
//   `plugins.disabled` 过滤掉谁 / `<distRoot>/plugins/` 里有哪些允许扩展名的文件。
#include "plugin/plugin_index.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>
#include <system_error>
#include <utility>

#include <nlohmann/json.hpp>

#include "runtime/host_encoding.h"
#include "runtime/sha256.h"
#include "runtime/vfs.h"  // openHostFileUtf8（Windows 的 UTF-8 路径）

namespace lift::plugin {

namespace {

namespace fs = std::filesystem;

using Json = nlohmann::ordered_json;

constexpr std::uintmax_t kMaxEntryBytes = 16ull * 1024ull * 1024ull;

bool fail(PluginIndexError* err, const std::string& file, const std::string& key,
          const std::string& message) {
    if (err != nullptr) *err = PluginIndexError{file, key, message};
    return false;
}

fs::path pathFromUtf8(const std::string& text) {
#ifdef _WIN32
    return fs::path(lift::utf8ToWide(text));
#else
    return fs::path(text);
#endif
}

std::string utf8FromPath(const fs::path& path) {
#ifdef _WIN32
    return lift::wideToUtf8(path.wstring().c_str());
#else
    return path.string();
#endif
}

bool isIndexIdChar(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
           c == '_' || c == '-';
}

/** 运行期清单 id：`^[A-Za-z0-9_-]{1,64}$`（与 `--plugin` 的 id 同一形状；⛔ 不含 `.`）。 */
bool isIndexId(const std::string& id) {
    if (id.empty() || id.size() > 64) return false;
    for (const char c : id) {
        if (!isIndexIdChar(c)) return false;
    }
    return true;
}

/** 用户脚本 id：`^[A-Za-z0-9._-]{1,64}$`（与 `plugins.*` 配置元素同一形状；允许 stem 里有 `.`）。 */
bool isUserPluginId(const std::string& id) {
    if (id.empty() || id.size() > 64) return false;
    for (const char c : id) {
        const bool alpha = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
        const bool digit = c >= '0' && c <= '9';
        if (!alpha && !digit && c != '.' && c != '_' && c != '-') return false;
    }
    return true;
}

bool isLowerHexSha(const std::string& text) {
    if (text.size() != 64) return false;
    for (const char c : text) {
        const bool digit = c >= '0' && c <= '9';
        const bool lower = c >= 'a' && c <= 'f';
        if (!digit && !lower) return false;
    }
    return true;
}

bool isAbsoluteEntry(const std::string& entry) {
    if (entry.empty()) return false;
    if (entry[0] == '/' || entry[0] == '\\') return true;
    const unsigned char c0 = static_cast<unsigned char>(entry[0]);
    const bool drive = (c0 >= 'A' && c0 <= 'Z') || (c0 >= 'a' && c0 <= 'z');
    return drive && entry.size() >= 3 && entry[1] == ':' &&
           (entry[2] == '/' || entry[2] == '\\');
}

bool hasAllowedScriptExtension(const std::string& name, std::string* stem, std::string* ext) {
    const std::size_t dot = name.find_last_of('.');
    if (dot == std::string::npos || dot == 0 || dot + 1 >= name.size()) return false;
    const std::string suffix = name.substr(dot);
    if (suffix != ".ts" && suffix != ".js" && suffix != ".mts") return false;
    if (stem != nullptr) *stem = name.substr(0, dot);
    if (ext != nullptr) *ext = suffix;
    return true;
}

/**
 * `entry` 的机械判据（唯一一份）：
 *   · POSIX 相对路径，**必须**以 `resources/plugins/` 开头；
 *   · 其后只能是一个文件名（⛔ 子目录 / ⛔ `..` / ⛔ 绝对 / ⛔ 反斜杠 / ⛔ 盘符）；
 *   · 扩展名 ∈ `.ts/.js/.mts`；stem **必须** == id（可审计冗余）。
 */
bool validateEntry(const std::string& entry, const std::string& id, std::string* why) {
    if (entry.empty()) {
        *why = "entry 不能为空";
        return false;
    }
    if (entry.find('\\') != std::string::npos) {
        *why = "entry 必须用 POSIX 分隔符（`/`），⛔ 不许反斜杠";
        return false;
    }
    if (isAbsoluteEntry(entry)) {
        *why = "entry 必须是相对 distRoot 的路径，⛔ 不许绝对路径 / 盘符";
        return false;
    }
    const std::string prefix = "resources/plugins/";
    if (entry.compare(0, prefix.size(), prefix) != 0) {
        *why = "entry 必须在 `resources/plugins/` 下（实际 `" + entry + "`）";
        return false;
    }
    const std::string rest = entry.substr(prefix.size());
    if (rest.find('/') != std::string::npos) {
        *why = "entry 只能是 `resources/plugins/<id>.<ext>`（⛔ 子目录 / `..`）：`" + entry + "`";
        return false;
    }
    std::string stem;
    std::string ext;
    if (!hasAllowedScriptExtension(rest, &stem, &ext)) {
        *why = "entry 的扩展名必须是 .ts / .js / .mts：`" + entry + "`";
        return false;
    }
    (void)ext;
    if (stem != id) {
        *why = "entry 的文件名 stem 必须 == id（id=`" + id + "`，stem=`" + stem + "`）";
        return false;
    }
    return true;
}

bool readWholeFile(const fs::path& path, std::string* out, std::string* why) {
    std::error_code ec;
    if (!fs::is_regular_file(path, ec) || ec) {
        *why = "不是常规文件（缺件 / 是目录 / 权限不足）";
        return false;
    }
    const std::uintmax_t size = fs::file_size(path, ec);
    if (ec) {
        *why = "读不到文件大小";
        return false;
    }
    if (size > kMaxEntryBytes) {
        *why = "文件过大（" + std::to_string(size) + " B > 上限 " +
               std::to_string(kMaxEntryBytes) + " B）";
        return false;
    }
    const std::string utf8 = utf8FromPath(path);
    std::FILE* f = lift::openHostFileUtf8(utf8, "rb");
    if (f == nullptr) {
        *why = "打不开";
        return false;
    }
    out->assign(static_cast<std::size_t>(size), '\0');
    std::size_t got = 0;
    if (size != 0) got = std::fread(out->data(), 1, out->size(), f);
    std::fclose(f);
    if (got != out->size()) {
        *why = "读取不完整";
        return false;
    }
    return true;
}

fs::path entryPath(const std::string& dist_root, const std::string& entry) {
    fs::path path = pathFromUtf8(dist_root);
    std::size_t start = 0;
    while (start <= entry.size()) {
        const std::size_t slash = entry.find('/', start);
        const std::string segment =
            entry.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
        path /= pathFromUtf8(segment);
        if (slash == std::string::npos) break;
        start = slash + 1;
    }
    return path;
}

std::string stemOfName(const std::string& name) {
    const std::size_t dot = name.find_last_of('.');
    return dot == std::string::npos ? name : name.substr(0, dot);
}

bool warnedIdsContains(const std::vector<std::string>& ids, const std::string& id) {
    return std::find(ids.begin(), ids.end(), id) != ids.end();
}

}  // namespace

std::string formatPluginIndexError(const PluginIndexError& err) {
    if (err.empty()) return std::string();
    std::string out = err.file.empty() ? std::string("<清单>") : err.file;
    if (!err.key.empty()) out += ": " + err.key;
    out += ": " + err.message;
    return out;
}

bool parsePluginIndex(const std::string& text, const std::string& file, PluginIndex* out,
                      PluginIndexError* err) {
    if (err != nullptr) *err = PluginIndexError{};
    if (out == nullptr) return fail(err, file, "", "内部错误：输出为空");
    *out = PluginIndex{};

    const Json doc = Json::parse(text, nullptr, /*allow_exceptions=*/false);
    if (doc.is_discarded()) return fail(err, file, "", "不是合法 JSON（语法错）");
    if (!doc.is_object()) return fail(err, file, "", "顶层必须是 JSON 对象（{…}）");

    if (!doc.contains("schema")) {
        return fail(err, file, "schema", "缺 schema（期望整数 1）");
    }
    if (!doc.at("schema").is_number_integer() || doc.at("schema").get<long long>() != 1) {
        return fail(err, file, "schema",
                    "期望整数 1（收到 " + doc.at("schema").dump() + "）");
    }
    if (!doc.contains("plugins")) return fail(err, file, "plugins", "缺 plugins（期望数组）");
    if (!doc.at("plugins").is_array()) {
        return fail(err, file, "plugins", "期望数组（可以是空数组）");
    }

    PluginIndex parsed;
    parsed.schema = 1;
    for (auto it = doc.begin(); it != doc.end(); ++it) {
        const std::string key = it.key();
        if (key == "schema" || key == "plugins") continue;
        if (!key.empty() && key[0] == '_') continue;
        parsed.warnings.push_back("忽略未知顶层字段 `" + key + "`（前向兼容）");
    }

    const Json& list = doc.at("plugins");
    for (std::size_t i = 0; i < list.size(); ++i) {
        const Json& item = list.at(i);
        const std::string at = "plugins[" + std::to_string(i) + "]";
        if (!item.is_object()) return fail(err, file, at, "期望对象 {id,name?,entry,sha256}");

        PluginIndexEntry entry;
        bool has_id = false;
        bool has_entry = false;
        bool has_sha = false;
        for (auto it = item.begin(); it != item.end(); ++it) {
            const std::string key = it.key();
            if (!key.empty() && key[0] == '_') continue;
            const Json& value = it.value();
            if (key == "id") {
                if (!value.is_string()) return fail(err, file, at + ".id", "期望字符串");
                entry.id = value.get<std::string>();
                has_id = true;
            } else if (key == "name") {
                if (!value.is_string()) return fail(err, file, at + ".name", "期望字符串");
                entry.name = value.get<std::string>();
            } else if (key == "entry") {
                if (!value.is_string()) return fail(err, file, at + ".entry", "期望字符串");
                entry.entry = value.get<std::string>();
                has_entry = true;
            } else if (key == "sha256") {
                if (!value.is_string()) return fail(err, file, at + ".sha256", "期望字符串");
                entry.sha256 = value.get<std::string>();
                has_sha = true;
            } else {
                parsed.warnings.push_back("忽略 " + at + " 的未知字段 `" + key + "`（前向兼容）");
            }
        }

        if (!has_id) return fail(err, file, at + ".id", "缺 id");
        if (!isIndexId(entry.id)) {
            return fail(err, file, at + ".id",
                        "形状必须是 ^[A-Za-z0-9_-]{1,64}$（收到 `" + entry.id + "`）");
        }
        if (entry.id == "hud") return fail(err, file, at + ".id", "`hud` 是保留 id");
        for (const PluginIndexEntry& seen : parsed.entries) {
            if (seen.id == entry.id) {
                return fail(err, file, at + ".id", "重复 id `" + entry.id + "`");
            }
        }
        if (!has_entry) return fail(err, file, at + ".entry", "缺 entry");
        std::string why;
        if (!validateEntry(entry.entry, entry.id, &why)) {
            return fail(err, file, at + ".entry", why);
        }
        if (!has_sha) return fail(err, file, at + ".sha256", "缺 sha256");
        if (!isLowerHexSha(entry.sha256)) {
            return fail(err, file, at + ".sha256",
                        "期望小写 64 位十六进制（收到 `" + entry.sha256 + "`）");
        }
        parsed.entries.push_back(std::move(entry));
    }

    *out = std::move(parsed);
    return true;
}

bool resolvePluginIndex(const std::string& dist_root, const std::vector<PluginIndexEntry>& entries,
                        std::vector<ResolvedPluginEntry>* out, PluginIndexError* err) {
    if (err != nullptr) *err = PluginIndexError{};
    if (out == nullptr) return fail(err, "", "", "内部错误：输出为空");
    out->clear();
    if (dist_root.empty()) return fail(err, "", "", "distRoot 为空（无法解析清单条目）");

    for (const PluginIndexEntry& entry : entries) {
        if (!isIndexId(entry.id)) {
            return fail(err, "", "id",
                        "形状必须是 ^[A-Za-z0-9_-]{1,64}$（收到 `" + entry.id + "`）");
        }
        std::string why;
        if (!validateEntry(entry.entry, entry.id, &why)) {
            return fail(err, "", "entry", why);
        }
        const fs::path path = entryPath(dist_root, entry.entry);
        const std::string path_text = utf8FromPath(path);
        std::string bytes;
        if (!readWholeFile(path, &bytes, &why)) {
            return fail(err, path_text, "entry",
                        why + "（包不完整：清单列了 `" + entry.entry + "`，distRoot 下没有它）");
        }
        const std::string actual = lift::toHex(lift::sha256(bytes.data(), bytes.size()));
        if (actual != entry.sha256) {
            return fail(err, path_text, "sha256",
                        "入口 sha256 与清单不符（期望 " + entry.sha256.substr(0, 12) +
                            "…，实际 " + actual.substr(0, 12) + "…）");
        }
        out->push_back(ResolvedPluginEntry{entry.id, entry.name, path_text, entry.entry,
                                           entry.sha256});
    }
    return true;
}

PluginCatalog loadPluginCatalog(const std::string& dist_root) {
    PluginCatalog catalog;
    if (dist_root.empty()) {
        catalog.status = PluginCatalog::Status::Error;
        catalog.error = PluginIndexError{"", "distRoot", "distRoot 为空（无法定位插件清单）"};
        return catalog;
    }
    const fs::path root = pathFromUtf8(dist_root);
    catalog.index_file = utf8FromPath(root / "resources" / "plugins" / "index.json");
    catalog.manifest_file = utf8FromPath(root / "resources" / "manifest.json");

    std::error_code ec;
    const bool index_exists =
        fs::is_regular_file(pathFromUtf8(catalog.index_file), ec) && !ec;
    ec.clear();
    const bool manifest_exists =
        fs::is_regular_file(pathFromUtf8(catalog.manifest_file), ec) && !ec;

    if (!index_exists) {
        if (!manifest_exists) {
            catalog.status = PluginCatalog::Status::DevBuild;
            catalog.note = "没有发行插件清单（开发构建）⇒ 不自动装载";
            return catalog;
        }
        catalog.status = PluginCatalog::Status::Error;
        catalog.error = PluginIndexError{
            catalog.index_file, "",
            "包不完整：resources/manifest.json 在场但缺少 resources/plugins/index.json"};
        return catalog;
    }

    std::string text;
    std::string why;
    if (!readWholeFile(pathFromUtf8(catalog.index_file), &text, &why)) {
        catalog.status = PluginCatalog::Status::Error;
        catalog.error =
            PluginIndexError{catalog.index_file, "", "读不了插件清单：" + why};
        return catalog;
    }

    PluginIndex index;
    PluginIndexError err;
    if (!parsePluginIndex(text, catalog.index_file, &index, &err)) {
        catalog.status = PluginCatalog::Status::Error;
        catalog.error = std::move(err);
        return catalog;
    }
    if (!resolvePluginIndex(dist_root, index.entries, &catalog.resolved, &err)) {
        catalog.status = PluginCatalog::Status::Error;
        catalog.error = std::move(err);
        return catalog;
    }
    catalog.status = PluginCatalog::Status::Ok;
    catalog.entries = std::move(index.entries);
    catalog.warnings = std::move(index.warnings);
    return catalog;
}

PluginPathPlan collectPluginPaths(const PluginCatalog& catalog, const std::string& dist_root,
                                  const std::vector<std::string>& disabled,
                                  const std::vector<std::string>& user_enabled) {
    PluginPathPlan plan;
    if (catalog.failed() || catalog.status == PluginCatalog::Status::NotLoaded) return plan;

    std::vector<std::string> warnings;
    if (catalog.ok()) {
        const std::vector<PluginIndexEntry> enabled =
            enabledBundledEntries(catalog.entries, disabled, &warnings);
        for (const PluginIndexEntry& entry : enabled) {
            const ResolvedPluginEntry* resolved = nullptr;
            for (const ResolvedPluginEntry& candidate : catalog.resolved) {
                if (candidate.id == entry.id) {
                    resolved = &candidate;
                    break;
                }
            }
            if (resolved == nullptr) {
                warnings.push_back("随包插件 `" + entry.id + "` 没有解析出的装载路径 ⇒ 忽略");
                continue;
            }
            plan.paths.push_back(resolved->path);
            plan.bundle_ids.push_back(entry.id);
        }
    }
    // ★ `DevBuild`（没有发行清单）只关掉**随包**来源；用户脚本来源与清单无关（设计 §1）⇒
    //   `<distRoot>/plugins/` + `plugins.user_enabled` 在开发构建里照常生效。

    const UserPluginScan scan = scanUserPlugins(dist_root, user_enabled);
    plan.user_discovered = scan.discovered;
    warnings.insert(warnings.end(), scan.warnings.begin(), scan.warnings.end());
    plan.paths.insert(plan.paths.end(), scan.enabled.begin(), scan.enabled.end());
    plan.warnings = std::move(warnings);
    return plan;
}

std::vector<PluginIndexEntry> enabledBundledEntries(const std::vector<PluginIndexEntry>& entries,
                                                    const std::vector<std::string>& disabled,
                                                    std::vector<std::string>* warnings) {
    std::vector<std::string> excluded;
    std::vector<std::string> seen_disabled;
    for (const std::string& id : disabled) {
        if (warnedIdsContains(seen_disabled, id)) continue;  // 重复项只算一次（含未知 id）
        seen_disabled.push_back(id);
        bool found = false;
        for (const PluginIndexEntry& entry : entries) {
            if (entry.id == id) {
                found = true;
                break;
            }
        }
        if (!found) {
            if (warnings != nullptr) {
                warnings->push_back("`plugins.disabled` 里的 id `" + id +
                                    "` 不在随包清单里 ⇒ 忽略（降级发行 / 前向兼容）");
            }
            continue;
        }
        excluded.push_back(id);
    }

    std::vector<PluginIndexEntry> out;
    out.reserve(entries.size());
    for (const PluginIndexEntry& entry : entries) {
        if (warnedIdsContains(excluded, entry.id)) continue;
        out.push_back(entry);
    }
    return out;
}

UserPluginScan scanUserPlugins(const std::string& dist_root,
                               const std::vector<std::string>& enabled_ids) {
    UserPluginScan scan;
    if (dist_root.empty()) return scan;

    const fs::path plugins_dir = pathFromUtf8(dist_root) / "plugins";

    struct Candidate {
        std::string stem;
        std::string name;
        fs::path path;
    };
    std::vector<Candidate> candidates;
    std::error_code ec;
    const fs::file_status dir_status = fs::status(plugins_dir, ec);
    // ★ win32 实测（clang-cl + MSVC STL）：`status()` 对**不存在**也会置 `ec`
    //   （`ERROR_FILE_NOT_FOUND` → "The system cannot find the file specified."）⇒ 判"不存在"
    //   必须看 `file_type::not_found` / `no_such_file_or_directory`，⛔ 不能只看 `ec`。
    const bool dir_missing = dir_status.type() == fs::file_type::not_found ||
                             ec == std::errc::no_such_file_or_directory;
    const bool dir_exists = !dir_missing && !ec && fs::is_directory(dir_status);
    if (!dir_exists) {
        // ★ 目录**不存在** = 正常（开发机 / 没放脚本）⇒ 静默（`enabled_ids` 非空时仍 warn 缺件）；
        //   "存在但不是目录 / 打不开"会被当成空目录 ⇒ 要有一行 warn（否则玩家把 `plugins/` 弄成
        //   同名文件后，界面上只看到"没有插件"、stderr 也一个字没有）。⛔ 不 exit、语义仍是当空目录。
        if (!dir_missing) {
            if (ec) {
                scan.warnings.push_back("用户脚本目录 `" + utf8FromPath(plugins_dir) +
                                        "` 无法访问（" + ec.message() +
                                        "）⇒ 当空目录处理，不装载用户脚本");
            } else {
                scan.warnings.push_back("用户脚本目录 `" + utf8FromPath(plugins_dir) +
                                        "` 不是目录 ⇒ 当空目录处理，不装载用户脚本");
            }
        }
    } else {
        fs::directory_iterator it(plugins_dir, ec);
        if (ec) {
            scan.warnings.push_back("用户脚本目录 `" + utf8FromPath(plugins_dir) + "` 打不开（" +
                                    ec.message() + "）⇒ 当空目录处理，不装载用户脚本");
            return scan;
        }
        for (const fs::directory_entry& de : it) {
            std::error_code file_ec;
            if (!de.is_regular_file(file_ec) || file_ec) continue;  // 跟随符号链接，只收常规文件
            const std::string name = utf8FromPath(de.path().filename());
            std::string ext;
            if (!hasAllowedScriptExtension(name, nullptr, &ext)) continue;
            (void)ext;
            const std::string stem = stemOfName(name);
            if (!isUserPluginId(stem)) continue;  // 中文 / 超长 / 坏字符 ⇒ 不列（否则下次载入硬错）
            candidates.push_back(Candidate{stem, name, de.path()});
        }
    }
    std::sort(candidates.begin(), candidates.end(),
              [](const Candidate& a, const Candidate& b) {
                  if (a.stem != b.stem) return a.stem < b.stem;
                  return a.name < b.name;
              });
    for (std::size_t i = 0; i < candidates.size(); ++i) {
        // 同 stem 只留排序第一份（discovered 是"可显示的插件"；重复文件由下面 warning 说明）。
        if (i != 0 && candidates[i].stem == candidates[i - 1].stem) continue;
        scan.discovered.push_back(utf8FromPath(candidates[i].path));
    }

    // 同名 stem（`x.ts` + `x.js`）⇒ 排序靠前的那份赢，并留一条说明（⛔ 静默取随机一份）。
    for (std::size_t i = 1; i < candidates.size(); ++i) {
        if (candidates[i].stem == candidates[i - 1].stem) {
            scan.warnings.push_back("`plugins/` 下 id `" + candidates[i].stem +
                                    "` 有多个入口；按文件名排序取第一个 `" +
                                    candidates[i - 1].name + "`（忽略 `" + candidates[i].name +
                                    "`）");
        }
    }

    std::vector<std::string> seen_ids;
    for (const std::string& id : enabled_ids) {
        if (warnedIdsContains(seen_ids, id)) continue;  // 重复项只算一次
        seen_ids.push_back(id);
        bool found = false;
        for (const Candidate& candidate : candidates) {
            if (candidate.stem != id) continue;
            scan.enabled.push_back(utf8FromPath(candidate.path));
            found = true;
            break;
        }
        if (!found) {
            scan.warnings.push_back("`plugins.user_enabled` 里的 id `" + id +
                                    "` 在 `<distRoot>/plugins/` 下没有 .ts / .js / .mts ⇒ 忽略");
        }
    }
    return scan;
}

}  // namespace lift::plugin
