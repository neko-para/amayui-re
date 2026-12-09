// emulator-lift · 启动期脚本索引（实现；口径 / 数据来源见 script_index.h）
#include "core/script_index.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <utility>

#include "core/cp932.h"
#include "core/lzss.h"
#include "core/vfs.h"

namespace lift {
namespace {

// ---- 盘上布局（唯一真源 = `packages/age-format/src/alf.mts` 的 `LAYOUTS`）----
//   S4：hdr 300 / addonPos 268 / arcEntry 256 / filName 64 / filEntry 80（单字节名字，CP932）
//   S5：hdr 540 / addonPos 532 / arcEntry 512 / filName 128 / filEntry 144（UTF-16LE 名字）
constexpr std::uint32_t kSectHdrSize = 12;
constexpr std::uint32_t kS4Header = 300;
constexpr std::uint32_t kS4AddonPos = 268;
constexpr std::uint32_t kS4ArcEntry = 256;
constexpr std::uint32_t kS4FileName = 64;
constexpr std::uint32_t kS4FileEntry = 80;
constexpr std::uint32_t kS5Header = 540;
constexpr std::uint32_t kS5AddonPos = 532;
constexpr std::uint32_t kS5ArcEntry = 512;
constexpr std::uint32_t kS5FileName = 128;
constexpr std::uint32_t kS5FileEntry = 144;
// 插件合成的未压缩 S4AI（`plugin_script_bins.cpp`）：268 B 头（区号在 +264），TOC 从 268 起。
constexpr std::uint32_t kS4AiHeader = 268;
constexpr std::uint32_t kZoneOffsetInHeader = 264;  // S4AI / S4AC 的区号；S5 对称取 addonPos - 4
// TOC 里条目数的合理上界（与 `engine_marker.h` 的 `kMaxFileEntries` 同一条防御口径）。
constexpr std::uint32_t kMaxTocEntries = 1u << 20;
// 解压后目录区的上界：本安装树最大 = SYS4INI 的 1,692,004 B（≈1.6 MiB）⇒ 64 MiB 留足余量，
// 同时挡住"段头被读成巨大 original_length ⇒ 巨量分配"。
constexpr std::uint32_t kMaxTocBytes = 64u << 20;
// 一份索引文件的上界（防止把整块盘读进来；本安装树最大 446,558 B）。
constexpr std::uint64_t kMaxIndexFileBytes = 8u << 20;

bool readWholeHostFile(const std::string& host_path, std::uint64_t max_bytes,
                       std::vector<std::uint8_t>* out, std::string* error) {
    // ★ 复审 F2：**读前**先 stat 并判上限（影子层在 `--appdata` 里是用户可写的；一个被换成的
    //   巨文件不能先吃满内存再由调用方拒）。`hostFileInfo` 同时给 size + write time；取不到
    //   （非常规文件）就继续尝试读 —— 由 fopen / 读循环的累计上限兜底。
    std::uint64_t size = 0;
    std::uint64_t write_100ns = 0;
    if (hostFileInfo(host_path, &size, &write_100ns) && size > max_bytes) {
        if (error != nullptr) {
            *error = "宿主文件 \"" + host_path + "\" 是 " + std::to_string(size) + " B，超过上限 " +
                     std::to_string(max_bytes) + " B";
        }
        return false;
    }
    std::FILE* f = openHostFileUtf8(host_path, "rb");
    if (f == nullptr) {
        if (error != nullptr) *error = "打不开宿主文件 \"" + host_path + "\"";
        return false;
    }
    out->clear();
    std::uint8_t buf[8192];
    std::size_t n = 0;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) {
        // ★ 读循环里再判一次：stat 与 open 之间文件被换大 / 读数超过上限 ⇒ 当场中止（不读完）。
        if (out->size() + n > max_bytes) {
            std::fclose(f);
            out->clear();
            if (error != nullptr) {
                *error = "宿主文件 \"" + host_path + "\" 读入超过上限 " + std::to_string(max_bytes) + " B";
            }
            return false;
        }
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

// 读一条**索引文件**（`SYS4INI.BIN` / `*.AAI`）：先问 VFS 的虚拟层（插件合成件 / 测试夹具），
// 再走 `resolve` + 宿主读（影子 > bundle > 安装树，与引擎看到的同一份）。
bool readIndexFile(const Vfs& vfs, const std::string& guest_path, std::vector<std::uint8_t>* out,
                   std::string* error) {
    std::shared_ptr<const std::vector<std::uint8_t>> virtual_bytes;
    if (vfs.virtualFile(guest_path, &virtual_bytes) && virtual_bytes != nullptr) {
        if (virtual_bytes->size() > kMaxIndexFileBytes) {
            if (error != nullptr) {
                *error = "虚拟文件 \"" + guest_path + "\" 是 " +
                         std::to_string(virtual_bytes->size()) + " B，超过上限 " +
                         std::to_string(kMaxIndexFileBytes) + " B";
            }
            return false;
        }
        *out = *virtual_bytes;
        return true;
    }
    std::string host;
    std::string why;
    if (!vfs.resolve(guest_path, &host, &why, /*must_exist=*/true, /*resolve_case=*/true)) {
        if (error != nullptr) *error = "解析不到 \"" + guest_path + "\"：" + why;
        return false;
    }
    return readWholeHostFile(host, kMaxIndexFileBytes, out, error);
}

std::uint32_t readU32(const std::uint8_t* p, std::size_t at) {
    return static_cast<std::uint32_t>(p[at]) | (static_cast<std::uint32_t>(p[at + 1]) << 8) |
           (static_cast<std::uint32_t>(p[at + 2]) << 16) | (static_cast<std::uint32_t>(p[at + 3]) << 24);
}

bool startsWithAscii(const std::vector<std::uint8_t>& bytes, const char* sig) {
    const std::size_t n = std::strlen(sig);
    if (bytes.size() < n) return false;
    return std::memcmp(bytes.data(), sig, n) == 0;
}

// S5 的签名是 UTF-16LE（`Buffer.from(sig, 'utf16le')`）：`S\0 5\0 I\0 C\0`。
bool startsWithUtf16(const std::vector<std::uint8_t>& bytes, const char* sig) {
    const std::size_t n = std::strlen(sig);
    if (bytes.size() < n * 2) return false;
    for (std::size_t i = 0; i < n; ++i) {
        if (bytes[2 * i] != static_cast<std::uint8_t>(sig[i]) || bytes[2 * i + 1] != 0) return false;
    }
    return true;
}

struct Layout {
    bool unicode = false;
    std::uint32_t arc_entry = 0;
    std::uint32_t file_name = 0;
    std::uint32_t file_entry = 0;
};

/** S4 名字字段（定长、NUL 截断、CP932）→ UTF-8。非法 CP932 ⇒ 空名 + `why`（与 marker 的降级同口径）。 */
std::string decodeS4Name(const std::uint8_t* p, std::uint32_t field_len, std::string* why) {
    std::size_t n = 0;
    while (n < field_len && p[n] != 0) ++n;
    if (n == 0) return std::string();
    std::size_t bad = 0;
    const std::u16string wide =
        cp932ToWide(std::string_view(reinterpret_cast<const char*>(p), n), &bad);
    if (bad != 0) {
        if (why != nullptr) *why = "名字不是合法 CP932（与 marker 同口径：该条不可按名字订阅）";
        return std::string();
    }
    std::size_t bad_utf8 = 0;
    std::string out = utf16ToUtf8(wide, &bad_utf8, U'?');
    if (bad_utf8 != 0 || out.empty()) {
        if (why != nullptr) *why = "名字无法转成 UTF-8 / 为空";
        return std::string();
    }
    return out;
}

/** S5 名字字段（定长 UTF-16LE、双字节 NUL 截断）→ UTF-8。 */
std::string decodeS5Name(const std::uint8_t* p, std::uint32_t field_len, std::string* why) {
    std::size_t end = 0;
    for (std::size_t at = 0; at + 1 < field_len; at += 2) {
        if (p[at] == 0 && p[at + 1] == 0) break;
        end = at + 2;
    }
    if (end == 0) return std::string();
    std::u16string wide;
    wide.reserve(end / 2);
    for (std::size_t at = 0; at + 1 < end; at += 2) {
        wide.push_back(static_cast<char16_t>(static_cast<std::uint16_t>(p[at]) |
                                            (static_cast<std::uint16_t>(p[at + 1]) << 8)));
    }
    std::size_t bad_utf8 = 0;
    std::string out = utf16ToUtf8(wide, &bad_utf8, U'?');
    if (bad_utf8 != 0 || out.empty()) {
        if (why != nullptr) *why = "UTF-16 名字无法转成 UTF-8 / 为空";
        return std::string();
    }
    return out;
}

/** 解压后的目录区（TOC）→ 文件表名字。⛔ 不做任何"猜测填 0"，越界 = false + error。 */
bool parseToc(const std::vector<std::uint8_t>& toc, const Layout& layout,
              std::vector<std::string>* names, ScriptIndexStats* stats, const std::string& what,
              std::string* error) {
    names->clear();
    if (toc.size() < 4) {
        if (error != nullptr) *error = what + "：目录区 < 4 B，读不到 archive_count";
        return false;
    }
    const std::uint32_t archive_count = readU32(toc.data(), 0);
    if (archive_count > kMaxTocEntries) {
        if (error != nullptr) *error = what + "：archive_count=" + std::to_string(archive_count) + " 越界";
        return false;
    }
    std::uint64_t off = 4ull + static_cast<std::uint64_t>(archive_count) * layout.arc_entry;
    if (off + 4ull > toc.size()) {
        if (error != nullptr) {
            *error = what + "：archive 表（" + std::to_string(archive_count) + " × " +
                     std::to_string(layout.arc_entry) + " B）越过目录区";
        }
        return false;
    }
    const std::uint32_t file_count = readU32(toc.data(), static_cast<std::size_t>(off));
    off += 4ull;
    if (file_count > kMaxTocEntries) {
        if (error != nullptr) *error = what + "：file_count=" + std::to_string(file_count) + " 越界";
        return false;
    }
    if (off + static_cast<std::uint64_t>(file_count) * layout.file_entry > toc.size()) {
        if (error != nullptr) {
            *error = what + "：file 表（" + std::to_string(file_count) + " × " +
                     std::to_string(layout.file_entry) + " B）越过目录区（" +
                     std::to_string(toc.size()) + " B）";
        }
        return false;
    }
    names->reserve(file_count);
    std::size_t bad_names = 0;
    for (std::uint32_t i = 0; i < file_count; ++i) {
        const std::uint8_t* rec = toc.data() + off + static_cast<std::uint64_t>(i) * layout.file_entry;
        std::string why;
        std::string name = layout.unicode ? decodeS5Name(rec, layout.file_name, &why)
                                          : decodeS4Name(rec, layout.file_name, &why);
        if (name.empty()) {
            ++bad_names;
            if (stats != nullptr && stats->warnings.size() < 32) {
                stats->warnings.push_back(what + " 第 " + std::to_string(i) + " 条：" +
                                          (why.empty() ? "名字为空" : why));
            }
        }
        names->push_back(std::move(name));
    }
    return true;
}

/** 一份索引文件的解析结果。 */
struct ParsedIndex {
    bool synthetic = false;       // 插件合成的未压缩 S4AI
    bool unicode = false;         // S5 布局（区号位置未取证 ⇒ 只建 id→name）
    std::uint32_t zone = 0;
    std::vector<std::string> names;
};

/**
 * 解析一份 `SYS4INI.BIN` / `*.AAI` / 合成 `S4AI`。
 * 认不出的签名 ⇒ false（⛔ 不猜布局）。
 */
bool parseIndexBytes(const std::vector<std::uint8_t>& bytes, const std::string& what,
                     ParsedIndex* out, ScriptIndexStats* stats, std::string* error) {
    out->synthetic = false;
    out->unicode = false;
    out->zone = 0;
    out->names.clear();
    if (bytes.size() < 4) {
        if (error != nullptr) *error = what + "：文件 < 4 B";
        return false;
    }

    bool addon = false;
    std::uint32_t section_pos = 0;
    Layout layout;
    if (startsWithAscii(bytes, "S4AI")) {
        // ★ 插件合成件：268 B 头 + **未压缩** TOC（没有 S4SECTHDR）。区号在 +264。
        //   ★ 复审 nit：启动建索引时**不解析它的 TOC**（条目由 `mountScriptBins` 追加）⇒ 旧影子
        //   坏掉时不会冒出一条"解析失败"的假索引警告；只做"签名 + 区号"的形状识别。
        if (bytes.size() < kS4AiHeader + 4) {
            if (error != nullptr) *error = what + "：S4AI 文件 < 272 B，读不到 TOC";
            return false;
        }
        out->synthetic = true;
        out->zone = readU32(bytes.data(), kZoneOffsetInHeader);
        return true;
    }
    if (startsWithAscii(bytes, "S3IC") || startsWithAscii(bytes, "S4IC") ||
        startsWithAscii(bytes, "S3AC") || startsWithAscii(bytes, "S4AC")) {
        // 签名第 3 个字节：`I` = 本体（TOC 在 300）、`A` = 加装档（TOC 在 268，区号在 +264）。
        addon = bytes[2] == 'A';
        section_pos = addon ? kS4AddonPos : kS4Header;
        layout = Layout{false, kS4ArcEntry, kS4FileName, kS4FileEntry};
        if (addon) {
            if (bytes.size() < kS4AddonPos) {
                if (error != nullptr) *error = what + "：S4AC 文件 < 268 B，读不到区号";
                return false;
            }
            out->zone = readU32(bytes.data(), kZoneOffsetInHeader);
        }
    } else if (startsWithUtf16(bytes, "S5IC") || startsWithUtf16(bytes, "S5AC")) {
        addon = startsWithUtf16(bytes, "S5AC");
        out->unicode = true;
        section_pos = addon ? kS5AddonPos : kS5Header;
        layout = Layout{true, kS5ArcEntry, kS5FileName, kS5FileEntry};
        if (addon) {
            if (bytes.size() < kS5AddonPos) {
                if (error != nullptr) *error = what + "：S5AC 文件 < 532 B，读不到区号";
                return false;
            }
            // ★ 复审 F5：S5 的区号位置**未取证**（本安装树全是 S4，没有样本）——这里是按 S4 的
            //   对称性取的 `addonPos - 4`（S4 = 268 - 4 = 264）。调用方对 S5 **不建 name→id**
            //   （只建 id→name）⇒ 即使这一格推断错了，也不会出现"名字挂到错误的区、装上了但永不命中"。
            out->zone = readU32(bytes.data(), kS5AddonPos - 4);
        }
    } else {
        if (error != nullptr) {
            char head[16] = {0};
            const std::size_t n = bytes.size() < 8 ? bytes.size() : 8;
            for (std::size_t i = 0; i < n; ++i) {
                std::snprintf(head + i * 2, 3, "%02x", bytes[i]);
            }
            *error = what + "：认不出签名（前 8 字节 " + std::string(head) + "）";
        }
        return false;
    }
    if (section_pos + kSectHdrSize > bytes.size()) {
        if (error != nullptr) *error = what + "：段头（" + std::to_string(section_pos) + "）越过文件";
        return false;
    }
    const std::uint32_t original = readU32(bytes.data(), section_pos);
    const std::uint32_t packed_len = readU32(bytes.data(), section_pos + 8);
    if (original == 0 || original > kMaxTocBytes) {
        if (error != nullptr) {
            *error = what + "：段头 original_length=" + std::to_string(original) + " 越界（0 / > 64 MiB）";
        }
        return false;
    }
    if (static_cast<std::uint64_t>(section_pos) + kSectHdrSize + packed_len > bytes.size()) {
        if (error != nullptr) {
            *error = what + "：压缩数据越界（声明 " + std::to_string(packed_len) + " B，文件只剩 " +
                     std::to_string(bytes.size() - section_pos - kSectHdrSize) + " B）";
        }
        return false;
    }
    std::vector<std::uint8_t> toc(original);
    std::uint8_t ring[4096];
    if (!lzssDecode(bytes.data() + section_pos + kSectHdrSize, packed_len, toc.data(), original, ring)) {
        if (error != nullptr) {
            *error = what + "：LZSS 解压失败（压缩流截断 / comp_size 与 original 不符）";
        }
        return false;
    }
    if (!parseToc(toc, layout, &out->names, stats, what, error)) return false;
    return true;
}

}  // namespace

// =====================================================================================
// ScriptIndex
// =====================================================================================
void ScriptIndex::clear() {
    zone_names_.clear();
    zone_names_.resize(kScriptIndexZoneCount);
    names_.clear();
    by_name_.clear();
    entries_ = 0;
    named_ = 0;
    frozen_ = false;
}

bool ScriptIndex::add(std::uint32_t zone, std::uint32_t index, std::string name, bool lookup_by_name) {
    if (frozen_) return false;  // `startAll` 之后索引不再变（执行器；⛔ 不是注释约定）
    if (zone >= kScriptIndexZoneCount) return false;
    if (index >= kScriptIndexMaxEntriesPerZone) return false;
    if (zone_names_.size() != kScriptIndexZoneCount) zone_names_.resize(kScriptIndexZoneCount);
    std::vector<std::uint32_t>& slots = zone_names_[zone];
    if (index >= slots.size()) {
        const std::size_t grown = static_cast<std::size_t>(index) + 1;
        entries_ += static_cast<std::uint32_t>(grown - slots.size());  // 空洞也计入条目数（如实）
        slots.resize(grown, kNoName);
    }
    const std::uint32_t existing = slots[index];
    if (existing != kNoName) {
        // 同一个 (zone, index)：同名 ⇒ 幂等；异名 ⇒ 形状冲突（⛔ 静默改写一个已解析的 id）。
        return names_[existing] == name;
    }
    names_.push_back(std::move(name));
    const std::uint32_t slot = static_cast<std::uint32_t>(names_.size() - 1);
    slots[index] = slot;
    const std::string& stored = names_[slot];
    if (!stored.empty()) {
        ++named_;
        // `lookup_by_name == false`（S5 未取证布局）只建 id→name：不进 name→id。
        if (lookup_by_name) by_name_.emplace(stored, (zone << 24) | index);
    }
    return true;
}

bool ScriptIndex::addAlias(const std::string& name, std::uint32_t id) {
    if (frozen_) return false;
    if (name.empty()) return false;
    const auto it = by_name_.find(name);
    if (it != by_name_.end()) return it->second == id;  // 已存在：同 id 幂等、异 id 不覆盖
    by_name_.emplace(name, id);
    return true;
}

bool ScriptIndex::findId(const std::string& name, std::uint32_t* id) const {
    const auto it = by_name_.find(name);
    if (it == by_name_.end()) return false;
    if (id != nullptr) *id = it->second;
    return true;
}

const char* ScriptIndex::nameOf(std::uint32_t id) const {
    const std::uint32_t zone = id >> 24;
    const std::uint32_t index = id & 0x00FFFFFFu;
    if (zone >= zone_names_.size()) return nullptr;
    const std::vector<std::uint32_t>& slots = zone_names_[zone];
    if (index >= slots.size()) return nullptr;
    const std::uint32_t slot = slots[index];
    if (slot == kNoName || slot >= names_.size()) return nullptr;
    if (names_[slot].empty()) return nullptr;
    return names_[slot].c_str();
}

std::uint32_t ScriptIndex::zoneCount(std::uint32_t zone) const {
    return zone < zone_names_.size() ? static_cast<std::uint32_t>(zone_names_[zone].size()) : 0u;
}

// =====================================================================================
// buildScriptIndex
// =====================================================================================
bool buildScriptIndex(const Vfs& vfs, ScriptIndex* out, ScriptIndexStats* stats, std::string* error) {
    if (out == nullptr) {
        if (error != nullptr) *error = "buildScriptIndex: out 为空";
        return false;
    }
    out->clear();
    ScriptIndexStats st;

    // ---- ① 根：SYS4INI.BIN（zone 0；id = 文件表下标）----
    std::vector<std::uint8_t> root_bytes;
    std::string why;
    if (!readIndexFile(vfs, "SYS4INI.BIN", &root_bytes, &why)) {
        if (error != nullptr) *error = "脚本索引不可用（根读不到）：" + why;
        return false;
    }
    ParsedIndex root;
    if (!parseIndexBytes(root_bytes, "SYS4INI.BIN", &root, &st, &why)) {
        if (error != nullptr) *error = "脚本索引不可用（根解析失败）：" + why;
        return false;
    }
    if (root.synthetic) {
        if (error != nullptr) *error = "脚本索引不可用：SYS4INI.BIN 是插件合成的 S4AI（形状不对）";
        return false;
    }
    if (root.zone != 0) {
        if (error != nullptr) {
            *error = "脚本索引不可用：SYS4INI.BIN 的区号是 " + std::to_string(root.zone) + "（应为 0）";
        }
        return false;
    }
    if (root.names.empty()) {
        if (error != nullptr) *error = "脚本索引不可用：SYS4INI.BIN 的文件表是 0 条";
        return false;
    }
    // ★ 复审 F5：S5 的区号位置未取证 ⇒ 只建 `id → name`，不参与 `name → id`（保守：宁可让 S5
    //   上的插件订阅走旧的按名字匹配，也不把条目挂到推断错的区、产生静默永不命中）。
    const bool root_lookup_by_name = !root.unicode;
    if (!root_lookup_by_name && st.warnings.size() < 32) {
        st.warnings.push_back(
            "SYS4INI.BIN 是 S5 布局（区号位置未取证）⇒ 只建 id→name，不参与 name→id");
    }
    for (std::size_t i = 0; i < root.names.size(); ++i) {
        if (!out->add(0, static_cast<std::uint32_t>(i), root.names[i], root_lookup_by_name)) {
            if (st.warnings.size() < 32) {
                st.warnings.push_back("SYS4INI.BIN 第 " + std::to_string(i) + " 条与已登记条目冲突");
            }
        }
    }
    st.root_entries = static_cast<std::uint32_t>(root.names.size());

    // ---- ② 区：当前目录 *.AAI（区号取 AAI 头 +264，⛔ 不取文件名里的数字）----
    std::vector<HostDirEntry> listing;
    std::string find_why;
    if (!vfs.find("*.AAI", &listing, &find_why)) {
        // 枚举失败**不算**索引坏（根已经可用）：记一条降级原因，继续。
        st.warnings.push_back("枚举 *.AAI 失败：" + find_why);
    }
    struct AppendFile {
        std::uint32_t zone = 0;
        std::string file;
        ParsedIndex parsed;
    };
    std::vector<AppendFile> appends;
    for (const HostDirEntry& entry : listing) {
        if (!entry.is_file) continue;
        std::vector<std::uint8_t> bytes;
        std::string read_why;
        if (!readIndexFile(vfs, entry.name, &bytes, &read_why)) {
            st.warnings.push_back(entry.name + "：读不到（" + read_why + "）");
            continue;
        }
        ParsedIndex parsed;
        std::string parse_why;
        if (!parseIndexBytes(bytes, entry.name, &parsed, &st, &parse_why)) {
            st.warnings.push_back(entry.name + "：解析失败（" + parse_why + "）");
            continue;
        }
        if (parsed.synthetic) {
            // 插件合成的 APPEND06.AAI（virtual / 影子）：条目由 mountScriptBins 同步追加。
            ++st.synthetic_skipped;
            continue;
        }
        if (parsed.zone == 0 || parsed.zone >= kScriptIndexZoneCount) {
            st.warnings.push_back(entry.name + "：区号 " + std::to_string(parsed.zone) +
                                  " 越界（只接受 1..255）");
            continue;
        }
        appends.push_back(AppendFile{parsed.zone, entry.name, std::move(parsed)});
    }
    // 名字优先序 = 区 0 → 区 1..255 升序（同一个名字先到者赢）。文件枚举已按名字排序，这里再按
    // 区号排一次（区号与文件名里的数字**不保证**一致，见文件头）。
    std::sort(appends.begin(), appends.end(), [](const AppendFile& a, const AppendFile& b) {
        if (a.zone != b.zone) return a.zone < b.zone;
        return a.file < b.file;
    });
    std::uint32_t last_zone = 0;
    for (const AppendFile& append : appends) {
        if (append.zone == last_zone) {
            st.warnings.push_back(append.file + "：区号 " + std::to_string(append.zone) +
                                  " 与另一份 APPEND 重复，按文件名序先到者赢");
            continue;
        }
        last_zone = append.zone;
        ++st.append_files;
        st.append_entries += static_cast<std::uint32_t>(append.parsed.names.size());
        // 同 F5：S5 的区号未取证 ⇒ 只建 id→name。
        const bool lookup_by_name = !append.parsed.unicode;
        if (!lookup_by_name && st.warnings.size() < 32) {
            st.warnings.push_back(append.file +
                                  " 是 S5 布局（区号位置未取证）⇒ 只建 id→name，不参与 name→id");
        }
        for (std::size_t i = 0; i < append.parsed.names.size(); ++i) {
            if (!out->add(append.zone, static_cast<std::uint32_t>(i), append.parsed.names[i],
                          lookup_by_name)) {
                if (st.warnings.size() < 32) {
                    st.warnings.push_back(append.file + " 第 " + std::to_string(i) +
                                          " 条与已登记条目冲突");
                }
            }
        }
    }

    st.entries = out->count();
    st.named = out->namedCount();
    if (stats != nullptr) *stats = std::move(st);
    if (error != nullptr) error->clear();
    return true;
}

}  // namespace lift
