// emulator-lift · 插件脚本 BIN 注册（实现；口径见 plugin_script_bins.h）
#include "plugin/plugin_script_bins.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <system_error>

#include "core/host_encoding.h"
#include "core/vfs.h"

namespace lift::plugin {
namespace {

constexpr std::uint32_t kAppendZone = 6;
constexpr const char* kAppendAaiName = "APPEND06.AAI";
constexpr const char* kAppendAlfName = "APPEND06.ALF";
constexpr std::size_t kAaiHeaderBytes = 268;
constexpr std::size_t kFileRecordBytes = 80;

void putU32(std::vector<std::uint8_t>* out, std::size_t offset, std::uint32_t value) {
    (*out)[offset + 0] = static_cast<std::uint8_t>(value & 0xffu);
    (*out)[offset + 1] = static_cast<std::uint8_t>((value >> 8) & 0xffu);
    (*out)[offset + 2] = static_cast<std::uint8_t>((value >> 16) & 0xffu);
    (*out)[offset + 3] = static_cast<std::uint8_t>((value >> 24) & 0xffu);
}

void appendU32(std::vector<std::uint8_t>* out, std::uint32_t value) {
    const std::size_t at = out->size();
    out->resize(at + 4);
    putU32(out, at, value);
}

bool readHostFile(const std::string& host_path, std::vector<std::uint8_t>* out, std::string* error) {
    std::FILE* f = openHostFileUtf8(host_path, "rb");
    if (f == nullptr) {
        if (error != nullptr) *error = "打不开宿主文件 \"" + host_path + "\"";
        return false;
    }
    out->clear();
    std::uint8_t buf[8192];
    std::size_t n = 0;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) {
        out->insert(out->end(), buf, buf + n);
    }
    const bool bad = std::ferror(f) != 0;
    std::fclose(f);
    if (bad) {
        if (error != nullptr) *error = "读宿主文件失败 \"" + host_path + "\"";
        return false;
    }
    return true;
}

bool writeHostFile(const std::string& host_path, const std::vector<std::uint8_t>& bytes,
                   std::string* error) {
    std::FILE* f = openHostFileUtf8(host_path, "wb");
    if (f == nullptr) {
        if (error != nullptr) *error = "打不开写入目标 \"" + host_path + "\"";
        return false;
    }
    const std::size_t wrote = bytes.empty() ? 0 : std::fwrite(bytes.data(), 1, bytes.size(), f);
    const bool bad = wrote != bytes.size() || std::ferror(f) != 0;
    std::fclose(f);
    if (bad) {
        if (error != nullptr) *error = "写宿主文件失败 \"" + host_path + "\"";
        return false;
    }
    return true;
}

// `$6$<name>`：唯一、NUL 在 64B 内、无路径分隔符。
bool makeEntryName(const std::string& name, std::string* out, std::string* error) {
    if (name.empty()) {
        if (error != nullptr) *error = "BIN 名为空";
        return false;
    }
    for (const char c : name) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (u == '/' || u == '\\' || u == '\0' || u < 0x20u || u >= 0x7fu) {
            if (error != nullptr) {
                *error = "BIN 名只允许可打印 ASCII 且不能含路径分隔符：\"" + name + "\"";
            }
            return false;
        }
    }
    const std::string with_prefix = "$6$" + name;
    if (with_prefix.size() >= 64) {
        if (error != nullptr) *error = "BIN 名太长（`$6$<name>` 必须 < 64 B）：\"" + name + "\"";
        return false;
    }
    *out = with_prefix;
    return true;
}

// ★ 本文件里**宿主**路径的分隔符一律取 `preferred_separator`（win `\`、POSIX `/`）。
// ⛔ 与 guest 路径无关：`vfs.guestRoot() + "\\"` 那条是 Windows guest 语义，照旧写死 `\`。
constexpr char kHostSep = std::filesystem::path::preferred_separator;

std::string joinHostPath(const std::string& dir, const char* leaf) {
    std::string out = dir;
    while (!out.empty() && (out.back() == '\\' || out.back() == '/')) out.pop_back();
    out += kHostSep;
    out += leaf;
    return out;
}

// 相对路径折叠成宿主路径（`/` 与 `\` 都当分隔符；⛔ 不许绝对路径、不许 `..` 越界）。
// ★ 与 `Vfs` 的 guest 折叠不同：这是**宿主**路径，只做词法检查（真假由 `filesystem` 判）。
bool foldRelativeScriptPath(const std::string& rel_path, std::string* out, std::string* error) {
    if (rel_path.empty()) {
        if (error != nullptr) *error = "脚本文件名（path）为空";
        return false;
    }
    if (rel_path[0] == '/' || rel_path[0] == '\\' ||
        (rel_path.size() >= 2 && rel_path[1] == ':')) {
        if (error != nullptr) *error = "脚本文件名（path）必须是相对路径：" + rel_path;
        return false;
    }
    std::string folded;
    std::size_t i = 0;
    while (i < rel_path.size()) {
        std::size_t j = i;
        while (j < rel_path.size() && rel_path[j] != '/' && rel_path[j] != '\\') ++j;
        const std::string part = rel_path.substr(i, j - i);
        if (part == "..") {
            if (error != nullptr) *error = "脚本文件名（path）不许含 `..`：" + rel_path;
            return false;
        }
        if (!part.empty() && part != ".") {
            if (!folded.empty()) folded += kHostSep;
            folded += part;
        }
        i = (j < rel_path.size()) ? j + 1 : j;
    }
    if (folded.empty()) {
        if (error != nullptr) *error = "脚本文件名（path）折叠后为空：" + rel_path;
        return false;
    }
    *out = folded;
    return true;
}

}  // namespace

std::string joinRootBins(const std::string& root) {
    return joinHostPath(root, "bins");
}

bool readScriptFileBytes(const std::vector<std::string>& roots, const std::string& rel_path,
                         std::size_t max_bytes, std::vector<std::uint8_t>* out, std::string* error) {
    std::string folded;
    if (!foldRelativeScriptPath(rel_path, &folded, error)) return false;
    std::string tried;
    for (const std::string& root : roots) {
        if (root.empty()) continue;
        const std::string candidate = joinHostPath(root, folded.c_str());
        if (!tried.empty()) tried += "、";
        tried += candidate;
        std::error_code ec;
        if (!std::filesystem::is_regular_file(std::filesystem::path(utf8ToWide(candidate)), ec) || ec) {
            continue;
        }
        std::error_code size_ec;
        const auto size = std::filesystem::file_size(std::filesystem::path(utf8ToWide(candidate)), size_ec);
        if (!size_ec && size > static_cast<std::uintmax_t>(max_bytes)) {
            if (error != nullptr) {
                *error = "脚本文件 \"" + candidate + "\" 是 " + std::to_string(size) +
                         " B，超过上限 " + std::to_string(max_bytes) + " B";
            }
            return false;
        }
        if (!readHostFile(candidate, out, error)) return false;
        if (out->size() > max_bytes) {
            if (error != nullptr) {
                *error = "脚本文件 \"" + candidate + "\" 读入 " + std::to_string(out->size()) +
                         " B，超过上限 " + std::to_string(max_bytes) + " B";
            }
            return false;
        }
        if (out->size() < 8 || std::memcmp(out->data(), "SYS4450 ", 8) != 0) {
            if (error != nullptr) {
                *error = "脚本文件 \"" + candidate + "\" 的头不是 v4 \"SYS4450 \"（zone-6 只收 v4 BIN）";
            }
            return false;
        }
        return true;
    }
    if (error != nullptr) *error = "找不到脚本文件 \"" + rel_path + "\"（试过：" + tried + "）";
    return false;
}

bool parseScriptBinBackend(const std::string& text, ScriptBinBackend* out, std::string* error) {
    std::string lowered;
    lowered.reserve(text.size());
    for (char c : text) {
        lowered.push_back((c >= 'A' && c <= 'Z') ? static_cast<char>(c + ('a' - 'A')) : c);
    }
    if (lowered.empty() || lowered == "auto") {
        *out = ScriptBinBackend::Auto;
        return true;
    }
    if (lowered == "virtual") {
        *out = ScriptBinBackend::Virtual;
        return true;
    }
    if (lowered == "shadow") {
        *out = ScriptBinBackend::Shadow;
        return true;
    }
    if (error != nullptr) *error = "backend 必须是 \"auto\" / \"virtual\" / \"shadow\"（收到 \"" + text + "\"）";
    return false;
}

bool synthesizeAppend6(const Vfs& vfs, const std::vector<ui::PluginScriptBin>& bins,
                       std::vector<std::uint8_t>* aai, std::vector<std::uint8_t>* alf,
                       std::string* error) {
    if (bins.empty()) {
        if (error != nullptr) *error = "bins 为空";
        return false;
    }
    // ① 标题：**逐字节**复制 `SYS4INI.BIN[+8..NUL)`（⛔ 不硬编码 / 不 trim / 不转码）。
    std::string sys_host;
    std::string why;
    if (!vfs.resolve("SYS4INI.BIN", &sys_host, &why, /*must_exist=*/true, /*resolve_case=*/true)) {
        if (error != nullptr) *error = "读不到 SYS4INI.BIN（AAI 标题来源）：" + why;
        return false;
    }
    std::vector<std::uint8_t> sys_bytes;
    if (!readHostFile(sys_host, &sys_bytes, error)) return false;
    if (sys_bytes.size() <= 8) {
        if (error != nullptr) *error = "SYS4INI.BIN 太短（< 9 B），没有 +8 的标题";
        return false;
    }
    std::size_t title_len = 0;
    for (std::size_t i = 8; i < sys_bytes.size(); ++i) {
        if (sys_bytes[i] == 0) break;
        ++title_len;
    }
    if (title_len == 0) {
        if (error != nullptr) *error = "SYS4INI.BIN[+8] 是空标题";
        return false;
    }
    if (8 + title_len >= kAaiHeaderBytes - 4) {
        if (error != nullptr) *error = "SYS4INI.BIN 标题过长（" + std::to_string(title_len) + " B）";
        return false;
    }

    // ② 名字 + ALF。
    std::vector<std::string> names;
    names.reserve(bins.size());
    std::vector<std::uint32_t> offsets;
    std::vector<std::uint32_t> lengths;
    std::vector<std::uint8_t> alf_bytes;
    for (const ui::PluginScriptBin& bin : bins) {
        std::string entry_name;
        if (!makeEntryName(bin.name, &entry_name, error)) return false;
        for (const std::string& seen : names) {
            if (seen == entry_name) {
                if (error != nullptr) *error = "BIN 名重复：\"" + entry_name + "\"";
                return false;
            }
        }
        if (bin.bytes.empty()) {
            if (error != nullptr) *error = "BIN \"" + bin.name + "\" 是 0 字节";
            return false;
        }
        if (alf_bytes.size() > 0xffffffffull || bin.bytes.size() > 0xffffffffull) {
            if (error != nullptr) *error = "ALF 超出 32 位偏移范围";
            return false;
        }
        names.push_back(entry_name);
        offsets.push_back(static_cast<std::uint32_t>(alf_bytes.size()));
        lengths.push_back(static_cast<std::uint32_t>(bin.bytes.size()));
        alf_bytes.insert(alf_bytes.end(), bin.bytes.begin(), bin.bytes.end());
    }

    // ③ AAI = 268 B 头 + TOC。
    std::vector<std::uint8_t> out;
    out.assign(kAaiHeaderBytes, 0u);
    out[0] = 'S';
    out[1] = '4';
    out[2] = 'A';
    out[3] = 'I';
    for (std::size_t i = 0; i < title_len; ++i) out[8 + i] = sys_bytes[8 + i];
    // 标题的 NUL 已经在 0 填充里；zone 在 +264。
    putU32(&out, 264, kAppendZone);

    appendU32(&out, 1);  // archive_count
    const std::size_t archive_at = out.size();
    out.resize(archive_at + 256, 0u);
    std::snprintf(reinterpret_cast<char*>(out.data() + archive_at), 256, "%s", kAppendAlfName);
    appendU32(&out, static_cast<std::uint32_t>(bins.size()));
    for (std::size_t i = 0; i < bins.size(); ++i) {
        const std::size_t rec = out.size();
        out.resize(rec + kFileRecordBytes, 0u);
        std::snprintf(reinterpret_cast<char*>(out.data() + rec), 64, "%s", names[i].c_str());
        putU32(&out, rec + 64, 0);  // archive_index
        putU32(&out, rec + 68, static_cast<std::uint32_t>(i));  // file_index（引擎不读）
        putU32(&out, rec + 72, offsets[i]);
        putU32(&out, rec + 76, lengths[i]);
    }

    *aai = std::move(out);
    *alf = std::move(alf_bytes);
    return true;
}

bool mountScriptBins(Vfs& vfs, const std::string& appdata_dir,
                     const std::vector<ui::PluginScriptBin>& bins, ScriptBinBackend backend,
                     std::vector<std::uint32_t>* ids, std::string* error) {
    std::vector<std::uint8_t> aai;
    std::vector<std::uint8_t> alf;
    if (!synthesizeAppend6(vfs, bins, &aai, &alf, error)) return false;

    ScriptBinBackend use = backend;
    if (use == ScriptBinBackend::Auto) {
        use = appdata_dir.empty() ? ScriptBinBackend::Virtual : ScriptBinBackend::Shadow;
    }
    if (use == ScriptBinBackend::Shadow) {
        if (appdata_dir.empty()) {
            if (error != nullptr) *error = "backend=shadow 需要 --appdata（影子目录 = <appdata>/Game）";
            return false;
        }
        // `<appdata>/Game` 是写影子层（VFS 读侧最高优先）。路径是宿主 UTF-8 ⇒ 走 wide 构造。
        std::error_code ec;
        const std::filesystem::path game_dir(utf8ToWide(joinHostPath(appdata_dir, "Game")));
        std::filesystem::create_directories(game_dir, ec);
        if (ec) {
            if (error != nullptr) *error = "建影子目录失败：" + ec.message();
            return false;
        }
        if (!writeHostFile(joinHostPath(joinHostPath(appdata_dir, "Game"), kAppendAaiName), aai, error)) {
            return false;
        }
        if (!writeHostFile(joinHostPath(joinHostPath(appdata_dir, "Game"), kAppendAlfName), alf, error)) {
            return false;
        }
        // 影子文件是**刚出现**的 ⇒ 旧的负解析结论必须作废（C6 的失效点）。
        vfs.invalidatePathCache();
    } else {
        std::string why;
        const std::string aai_guest = vfs.guestRoot() + "\\" + kAppendAaiName;
        const std::string alf_guest = vfs.guestRoot() + "\\" + kAppendAlfName;
        if (!vfs.mountVirtualFile(aai_guest, std::move(aai), &why)) {
            if (error != nullptr) *error = "挂载虚拟 AAI 失败：" + why;
            return false;
        }
        if (!vfs.mountVirtualFile(alf_guest, std::move(alf), &why)) {
            if (error != nullptr) *error = "挂载虚拟 ALF 失败：" + why;
            return false;
        }
    }

    ids->clear();
    ids->reserve(bins.size());
    for (std::size_t i = 0; i < bins.size(); ++i) {
        ids->push_back((kAppendZone << 24) | static_cast<std::uint32_t>(i));
    }
    return true;
}

}  // namespace lift::plugin
