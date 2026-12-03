// emulator-lift · 发行 bundle 清单校验的实现（口径见 `bundle_manifest.h`）
//
// ★ 这是**唯一** include nlohmann 的 runtime TU（另一个消费者在 `aot/app_config_json.cpp`）。
// ★ 逐条校验**列出全部问题**（不是第一条就停）；schema / IO 失败是"整句 fatal"（不做逐条）。
// ★ `rel` 的分类（方案 A，父级裁决）：
//     · 在 `bundle_dir` 前缀之下 ⇒ 剥前缀后走 `Vfs::resolveBundleFile`（⛔ 不用 `Vfs::resolve`，
//       否则安装根里的旧文件会把 bundle 缺件补上）；
//     · 不在 bundle 之下（`fonts/…`）⇒ `dist_root + rel` 直接读。
// ★ `rel` 重复判定用 **ASCII 大小写不敏感**（与 `lookupSegment` 的折叠规则一致）。
#include "runtime/bundle_manifest.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "runtime/sha256.h"
#include "runtime/vfs.h"

namespace lift {
namespace {

namespace fs = std::filesystem;

// 清单本身 / 单个条目的读取上限（**防御性**：⛔ 不是 schema 语义，只防坏清单把宿主吃光）。
constexpr std::uint64_t kMaxManifestBytes = 8ull << 20;    // 8 MiB
constexpr std::size_t kMaxManifestEntries = 4096;
constexpr std::uint64_t kMaxHashedFileBytes = 256ull << 20;  // 256 MiB（真实最大件 = 字体 ~24 MiB）

fs::path pathFromUtf8(std::string_view s) {
    const std::u8string u(reinterpret_cast<const char8_t*>(s.data()), s.size());
    return fs::path(u);
}

std::string pathToUtf8(const fs::path& p) {
    const std::u8string u = p.u8string();
    return std::string(reinterpret_cast<const char*>(u.data()), u.size());
}

// `lexically_normal()` **保留末尾分隔符**（`.../dist/` 迭代时最后会多一个空组件）⇒ 前缀判定
// （逐组件比较）必须先去掉它，否则 `dist/` 与 `dist/fonts/x` 会被误判成"不在根下"。
fs::path normalizedHostPath(const fs::path& p) {
    fs::path n = p.lexically_normal();
    if (n != n.root_path() && !n.has_filename()) n = n.parent_path();
    return n;
}

std::string joinHostPath(const std::string& dir, const std::string& rel) {
    if (dir.empty()) return rel;
    std::string out = dir;
    const char last = out[out.size() - 1];
    if (last != '/' && last != '\\') out.push_back('/');
    out += rel;
    return out;
}

std::string normalizeSeps(std::string s) {
    for (char& c : s) {
        if (c == '\\') c = '/';
    }
    return s;
}

char asciiLowerChar(char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + ('a' - 'A')) : c; }

std::string foldAscii(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = asciiLowerChar(c);
    return out;
}

bool asciiEqualNoCase(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (asciiLowerChar(a[i]) != asciiLowerChar(b[i])) return false;
    }
    return true;
}

bool isHex64(std::string_view s) {
    if (s.size() != 64) return false;
    for (const char c : s) {
        const bool hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
        if (!hex) return false;
    }
    return true;
}

bool hasDrive(std::string_view s) {
    return s.size() >= 2 &&
           ((s[0] >= 'A' && s[0] <= 'Z') || (s[0] >= 'a' && s[0] <= 'z')) && s[1] == ':';
}

// `rel` 的形态校验（`\` 已归一成 `/`）：非空、无盘符 / 前导分隔符 / 空段 / `.` / `..` / 尾分隔符 /
// 控制字符。⛔ 不在这里做文件系统访问。
bool validateRel(const std::string& rel, std::string* why) {
    if (rel.empty()) {
        *why = "rel 为空";
        return false;
    }
    if (hasDrive(rel)) {
        *why = "rel 不能带盘符";
        return false;
    }
    if (rel.front() == '/') {
        *why = "rel 不能以前导分隔符开头";
        return false;
    }
    if (rel.back() == '/') {
        *why = "rel 不能以分隔符结尾";
        return false;
    }
    for (const char c : rel) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (u < 0x20u || u == 0x7Fu) {
            *why = "rel 含控制字符";
            return false;
        }
    }
    std::size_t start = 0;
    while (start <= rel.size()) {
        const std::size_t slash = rel.find('/', start);
        const std::string seg =
            rel.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
        if (seg.empty()) {
            *why = "rel 有空路径段";
            return false;
        }
        if (seg == "." || seg == "..") {
            *why = "rel 含 `.` / `..` 段";
            return false;
        }
        if (slash == std::string::npos) break;
        start = slash + 1;
    }
    return true;
}

bool readWholeFile(const std::string& host_path, std::uint64_t max_bytes, std::string* out,
                   std::string* why) {
    std::uint64_t size = 0;
    if (!hostFileInfo(host_path, &size, nullptr)) {
        *why = "宿主上不是可读的普通文件";
        return false;
    }
    if (size > max_bytes) {
        *why = "文件过大（" + std::to_string(size) + " B > 上限 " + std::to_string(max_bytes) + " B）";
        return false;
    }
    std::FILE* fp = openHostFileUtf8(host_path, "rb");
    if (fp == nullptr) {
        *why = "打不开";
        return false;
    }
    out->assign(static_cast<std::size_t>(size), '\0');
    std::size_t got = 0;
    if (size != 0) got = std::fread(out->data(), 1, out->size(), fp);
    std::fclose(fp);
    if (got != out->size()) {
        *why = "读取不完整";
        return false;
    }
    return true;
}

// `dist_root` 的相对路径（POSIX）；`under` = bundle 是否在 dist_root 之下。
bool bundleRelativeToDistRoot(const std::string& dist_root, const std::string& bundle_dir,
                              std::string* out_rel) {
    out_rel->clear();
    if (dist_root.empty() || bundle_dir.empty()) return false;
    const fs::path droot = normalizedHostPath(pathFromUtf8(dist_root));
    const fs::path bdir = normalizedHostPath(pathFromUtf8(bundle_dir));
    if (bdir == droot) return true;  // bundle == distRoot ⇒ 前缀为空
    const fs::path rel = bdir.lexically_relative(droot);
    if (rel.empty()) return false;
    auto it = rel.begin();
    if (it == rel.end()) return false;
    if (*it == fs::path("..")) return false;
    const std::string text = pathToUtf8(rel.lexically_normal());
    *out_rel = normalizeSeps(text);
    if (*out_rel == ".") out_rel->clear();
    while (!out_rel->empty() && out_rel->back() == '/') out_rel->pop_back();
    return true;
}

}  // namespace

BundleManifestReport verifyBundleManifest(const Vfs& vfs, const std::string& dist_root) {
    BundleManifestReport rep;
    if (!vfs.bundleEnabled()) return rep;  // NotEnabled：不读文件、无输出

    rep.status = BundleManifestStatus::Fatal;
    rep.path = joinHostPath(vfs.bundleDir(), "manifest.json");

    // ---- 1. 读清单 ----
    std::string text;
    {
        std::string why;
        if (!readWholeFile(rep.path, kMaxManifestBytes, &text, &why)) {
            rep.fatal = "清单读不出来：" + why;
            return rep;
        }
    }

    // ---- 2. 解析 ----
    nlohmann::json doc;
    try {
        doc = nlohmann::json::parse(text);
    } catch (const nlohmann::json::parse_error& e) {
        rep.fatal = "JSON 解析失败（byte " + std::to_string(e.byte) + "）：" + e.what();
        return rep;
    } catch (const nlohmann::json::exception& e) {
        rep.fatal = std::string("JSON 解析失败：") + e.what();
        return rep;
    }

    // ---- 3. schema（结构 / 值域）----
    std::vector<std::string> schema_errors;
    if (!doc.is_object()) {
        schema_errors.push_back("顶层必须是 object");
    } else {
        if (!doc.contains("schema")) {
            schema_errors.push_back("缺 schema 键");
        } else {
            const nlohmann::json& s = doc["schema"];
            bool schema_ok = false;
            if (s.is_number_unsigned()) {
                schema_ok = (s.get<std::uint64_t>() == 1u);
            } else if (s.is_number_integer()) {
                schema_ok = (s.get<long long>() == 1);
            }
            if (!schema_ok) schema_errors.push_back("schema 必须 == 1");
        }
    }

    // `files` 的结构在这里判；逐条值域在下面收集（全部列出，⛔ 不是第一条就停）。
    struct ParsedEntry {
        std::string rel;       // 原始写法（人读 / listing）
        std::string rel_norm;  // `\` → `/`
        std::string sha256;    // 原始写法（比较时大小写不敏感）
        std::uint64_t size = 0;
    };
    std::vector<ParsedEntry> parsed;
    if (doc.is_object()) {
        if (!doc.contains("files")) {
            schema_errors.push_back("缺 files 键");
        } else if (!doc["files"].is_array()) {
            schema_errors.push_back("files 必须是数组");
        } else if (doc["files"].empty()) {
            schema_errors.push_back("files 不能是空数组");
        } else if (doc["files"].size() > kMaxManifestEntries) {
            schema_errors.push_back("files 条目过多（" + std::to_string(doc["files"].size()) + " > " +
                                    std::to_string(kMaxManifestEntries) + "）");
        } else {
            std::vector<std::string> seen;
            const std::size_t n = doc["files"].size();
            for (std::size_t i = 0; i < n; ++i) {
                const nlohmann::json& e = doc["files"][i];
                const std::string where = "files[" + std::to_string(i) + "]";
                if (!e.is_object()) {
                    schema_errors.push_back(where + " 必须是 object");
                    continue;
                }
                bool entry_ok = true;
                ParsedEntry p;
                if (!e.contains("rel") || !e["rel"].is_string()) {
                    schema_errors.push_back(where + ".rel 必须是非空字符串");
                    entry_ok = false;
                } else {
                    p.rel = e["rel"].get<std::string>();
                    p.rel_norm = normalizeSeps(p.rel);
                    std::string why;
                    if (!validateRel(p.rel_norm, &why)) {
                        schema_errors.push_back(where + ".rel 非法：" + why + "（\"" + p.rel + "\"）");
                        entry_ok = false;
                    }
                }
                if (!e.contains("sha256") || !e["sha256"].is_string() ||
                    !isHex64(e["sha256"].get<std::string>())) {
                    schema_errors.push_back(where + ".sha256 必须是 64 位十六进制");
                    entry_ok = false;
                } else {
                    p.sha256 = e["sha256"].get<std::string>();
                }
                bool size_ok = false;
                if (e.contains("size")) {
                    const nlohmann::json& s = e["size"];
                    if (s.is_number_unsigned()) {
                        p.size = s.get<std::uint64_t>();
                        size_ok = true;
                    } else if (s.is_number_integer() && s.get<long long>() >= 0) {
                        p.size = static_cast<std::uint64_t>(s.get<long long>());
                        size_ok = true;
                    }
                }
                if (!size_ok) {
                    schema_errors.push_back(where + ".size 必须是非负整数");
                    entry_ok = false;
                }
                if (!entry_ok) continue;
                // `rel` 重复（ASCII 大小写不敏感）：Windows 上不可能同时存在，Linux 上会 [ambiguous]。
                const std::string key = foldAscii(p.rel_norm);
                if (std::find(seen.begin(), seen.end(), key) != seen.end()) {
                    schema_errors.push_back(where + ".rel 重复（ASCII 大小写不敏感）：\"" + p.rel + "\"");
                    continue;
                }
                seen.push_back(key);
                parsed.push_back(std::move(p));
            }
        }
    }

    if (!schema_errors.empty()) {
        std::string joined;
        for (const std::string& e : schema_errors) {
            if (!joined.empty()) joined += "\n  - ";
            joined += e;
        }
        rep.fatal = joined;
        return rep;
    }

    rep.entries = parsed.size();

    // ---- 4. `rel` 的分类：bundle 前缀（方案 A）----
    std::string bundle_rel;
    if (!bundleRelativeToDistRoot(dist_root, vfs.bundleDir(), &bundle_rel)) {
        rep.fatal = "bundle_dir 必须在资源根（dist_root）之下：\"" + vfs.bundleDir() + "\" 不在 \"" +
                    dist_root + "\" 之下";
        return rep;
    }

    // ---- 5. 逐条 size + sha256（列出全部问题）----
    const fs::path droot = normalizedHostPath(pathFromUtf8(dist_root));
    auto now = [] { return std::chrono::steady_clock::now(); };
    const auto t_start = now();
    for (const ParsedEntry& p : parsed) {
        bool under_bundle = false;
        std::string sub;
        if (bundle_rel.empty()) {
            under_bundle = true;
            sub = p.rel_norm;
        } else if (p.rel_norm.size() > bundle_rel.size() &&
                   asciiEqualNoCase(std::string_view(p.rel_norm).substr(0, bundle_rel.size()), bundle_rel) &&
                   p.rel_norm[bundle_rel.size()] == '/') {
            under_bundle = true;
            sub = p.rel_norm.substr(bundle_rel.size() + 1);
        }
        if (under_bundle && sub == "manifest.json") {
            // 清单不能列自己（否则改清单就改哈希，永远不自洽）。
            rep.problems.push_back({p.rel, "unreadable", "清单不能把 manifest.json 自己列进 files"});
            continue;
        }

        std::string host;
        if (under_bundle) {
            std::string why;
            if (!vfs.resolveBundleFile(sub, &host, &why)) {
                // ★ `[ambiguous]` / `[io]` / `[escape]` **不折成缺件**（它们不是"文件不在"）；
                //   只有 `[notfound]` 才是 missing，其余记 unreadable（读不出来）。
                const bool notfound = why.rfind("[notfound]", 0) == 0;
                rep.problems.push_back(
                    {p.rel, notfound ? "missing" : "unreadable",
                     why.empty() ? "bundle 层解析失败" : why});
                continue;
            }
        } else {
            // 在 bundle 之外（例：`fonts/…`）⇒ distRoot + rel 直接读（⛔ 不经过安装树）。
            if (dist_root.empty()) {
                rep.problems.push_back({p.rel, "missing", "dist_root 为空，无法解析 bundle 之外的条目"});
                continue;
            }
            const fs::path hp = normalizedHostPath(droot / pathFromUtf8(p.rel_norm));
            bool under_root = true;
            {
                auto r = droot.begin();
                auto q = hp.begin();
                for (; r != droot.end(); ++r, ++q) {
                    if (q == hp.end() || *r != *q) {
                        under_root = false;
                        break;
                    }
                }
            }
            if (!under_root) {
                rep.problems.push_back({p.rel, "missing", "条目落在资源根之外"});
                continue;
            }
            host = pathToUtf8(hp);
            std::error_code fec;
            const bool host_exists = fs::exists(pathFromUtf8(host), fec) && !fec;
            if (!host_exists) {
                rep.problems.push_back({p.rel, "missing", "宿主上不存在（" + host + "）"});
                continue;
            }
        }

        std::uint64_t actual_size = 0;
        if (!hostFileInfo(host, &actual_size, nullptr)) {
            rep.problems.push_back({p.rel, "unreadable", "宿主上读不到（不是普通文件 / 不存在）"});
            continue;
        }
        if (actual_size != p.size) {
            rep.problems.push_back({p.rel, "size",
                                    "清单 " + std::to_string(p.size) + " B / 实际 " +
                                        std::to_string(actual_size) + " B"});
            continue;  // size 已经错 ⇒ 跳过哈希
        }
        std::string data;
        std::string why;
        if (!readWholeFile(host, kMaxHashedFileBytes, &data, &why)) {
            rep.problems.push_back({p.rel, "unreadable", why});
            continue;
        }
        const std::array<std::uint8_t, 32> digest =
            sha256(data.data(), static_cast<std::size_t>(data.size()));
        const std::string actual_sha = toHex(digest);
        if (!equalsIgnoreCase(actual_sha, p.sha256)) {
            rep.problems.push_back(
                {p.rel, "sha256", "清单 " + p.sha256 + " / 实际 " + actual_sha});
            continue;
        }
        rep.total_bytes += p.size;
    }
    rep.sha256_seconds = std::chrono::duration<double>(now() - t_start).count();

    if (rep.problems.empty()) {
        rep.status = BundleManifestStatus::Ok;
    } else {
        rep.status = BundleManifestStatus::Fatal;
        rep.fatal.clear();
    }
    return rep;
}

}  // namespace lift
