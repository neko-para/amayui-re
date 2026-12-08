// emulator-lift · VFS 实现：Win32 guest 路径 ↔ 宿主路径（唯一根 = `--game-dir`）
//
// ★ 合同在 `vfs.h`（本文件只是它的实现）。口径与风险点（plan §6 S6 / §9 R2）：
//   · **唯一根**：guest 绝对路径按 `resolve` 的顺序匹配（见 vfs.h：overlay → guest 根前缀 →
//     `--appdata` 前缀 → 相对路径）；`guest 根前缀` 剥掉之后的余下部分**照旧**走分段解析；
//     `..` 越出根 ⇒ **失败**（⛔ 不夹回根里）。
//   · **写覆盖层**（2026-11-05，`REQ-01M6KNBE5FP87DAC93ZRQ1K1DK`，口径见 vfs.h 文件上方）：
//     `--game-dir` 只读 ⇒ 非特殊目录的**写**落到 `<--appdata>/Game/…`；**读先影子、再安装树**；
//     枚举合并两边（同名影子优先）。`installPathForSegments` 是旧解析的唯一实现（读 / 写共用），
//     影子那边只有 `shadowPathForSegments` / `shadowExistingForSegments` 两份 —— ⛔ shim 不拼路径。
//   · **guest 路径文本的编码**（2026-11-05 缺陷单 `🐞S2`）：入口用 `guestPathForLog` 归一成
//     UTF-8（guest 内存里的 A 版字节是 CP932）；规则只有一条，见 vfs.h。
//   · **错误串带 tag 前缀**（`[notfound]` / `[notdir]` / `[escape]` / `[ambiguous]` / `[invalid]`
//     / `[io]` / `[ready]`）：shim 侧靠 tag 映射成 Win32 错误码（映射表在 kernel32_file.cpp）。
//     ⛔ 别改 tag 文本而不改那张映射表。
//   · **大小写**：先精确匹配；否则在宿主目录项里做**只对 ASCII 段**的大小写不敏感**唯一**匹配
//     （日文名没有大小写 ⇒ 非 ASCII 段只做精确匹配）。多个候选 ⇒ `[ambiguous]`：Windows 上不会
//     发生；Linux/macOS 上必须显式失败，⛔ 不能按目录顺序猜一个。
//   · **枚举顺序**：`find()` 永远 `std::sort` 后返回（UTF-8 字节序，确定性优先于"像 Windows"）。
//     ⛔ 绝不用 `directory_iterator` 的默认顺序当判据（plan §8.3-4）。
//   · **通配符**只实现游戏实际用到的形态：`*`（任意串）/ `?`（**一个 UTF-8 码点**）/ `*.*`（匹配全部），
//     另按 Windows 语义补一条"尾部 `.*` 可省"（`foo.*` 也匹配 `foo`）。非法形态（`**` / 模式段为空
//     或以分隔符结尾 / 模式段是 `.` 或 `..`）⇒ 失败 + error，⛔ 不静默忽略。
//   · **时间**：三个时间（创建 / 访问 / 修改）走 **SDL3 `SDL_GetPathInfo`**（平台真值，实现里没有
//     `#ifdef`）；只有 SDL 失败时才退回 `std::filesystem::last_write_time`，并用
//     `fileTime100ns` 的"此刻两钟差值"近似 ⇒ 三值相同、只在同一次运行内单调。
//   · **宿主路径一律 UTF-8 字符串**。C++20 下用 `char8_t` 构造/取出 `fs::path`（与已弃用的
//     `u8path` 语义相同，但不触发弃用警告）；Windows 上 `fs::path` 内部是 wchar_t。
//   · 这是**叶子设施**：不碰 guest 内存、不打日志（shim 负责这些）。唯一的缓存是 **C6 的读路径
//     负缓存**（只存失败结论；按影子代失效，失效点见 vfs.h 的 `invalidatePathCache`；
//     以"写覆盖层启用时安装树只读"为**显式假设** —— 见 vfs.h 私有段 `NegativeKey` 上方；
//     ⛔ 目录枚举 `find()` 不缓存）。
//
// ⚠ 已知边界（M1 口径，按 plan §9 R2 "先只实现游戏实际用到的形态"）：
//   1. **8.3 短名不模拟**：`FindFirstFileA` 的 `cAlternateFileName` 由 shim 填 0；拿短名当输入
//      解析会 `[notfound]`。
//   2. **尾随点 / 尾随空格不折叠**：Windows 会去掉文件名尾部的 `.` / ` `，这里按字节原样处理
//      （Linux/macOS 上也必须原样，否则跨平台不一致）。
//   3. **一个盘符对多个根**：所有盘符都剥掉并映射到 game_dir（本模拟器只有一张"盘"）。
//   4. **`..` 的折叠只看文本**：不做符号链接感知（不 realpath）。宿主目录里若放了目录符号链接，
//      穿过它之后的路径仍按文本判定"在根下"；⛔ 这不是安全边界，只是路径映射。
#include "core/log.h"
#include "core/vfs.h"

#include <SDL3/SDL_filesystem.h>
#include <SDL3/SDL_time.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "core/cp932.h"

#if defined(__APPLE__)
#include <sys/stat.h>  // st_birthtimespec（SDL_GetPathInfo 在 POSIX 给的是 ctime）
#endif

#if !defined(_WIN32)
#include <sys/mman.h>  // mmap / munmap（大文件只读映射）
#include <sys/types.h>
#include <unistd.h>    // fseeko / ftello / off_t / fileno
#else
// ★ 只为 C7 的"大文件只读 mmap"（CreateFileMapping / MapViewOfFile）：与 kernel32_file.cpp 同一套
//   WIN32_LEAN_AND_MEAN + NOMINMAX 口径（不拉 GDI/COM 头，也不让 `min`/`max` 宏污染本文件）。
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <io.h>  // _get_osfhandle / _fileno
#include <windows.h>
#endif

namespace lift {
namespace {
namespace fs = std::filesystem;

// 1601-01-01 → 1970-01-01 的 100 ns 数（与 kernel32_time.cpp 的 kFiletimeEpochDelta 同一个常数）
constexpr std::int64_t kFileTimeEpochDelta = 116444736000000000ll;

// ---------------------------------------------------------------------------------------
// ★ 诊断计数（`LIFT_VFS_TIMING=1`；口径见 vfs.h 的 `VfsDiagCounters`）
//   ⛔ 只读计量：三个原子只在关档判定为真时 +1；关档时 `lookupSegment` 只多一次静态 bool 判定。
//   ★ 用 relaxed 原子：控制层（另一条线程）也会走 `resolve`，这些计数只用于人读的读数，
//     不与任何判定绑定（丢了也只是读数偏小）。
// ---------------------------------------------------------------------------------------
std::atomic<std::uint64_t> g_diag_seg_lookups{0};
std::atomic<std::uint64_t> g_diag_dir_enums{0};
std::atomic<std::uint64_t> g_diag_neg_hits{0};

// ★ 写覆盖层的影子目录：`<--appdata>/Game`（口径见 vfs.h 文件上方）。
//   ⛔ 不要把它挪到 `Roaming` / `Local` / `Documents` 里：那三个是 guest 特殊目录的映射脚手架，
//   语义是"guest 的 AppData 视图"；影子目录是"安装树的写落点"，两件事分开才不会互相污染。
constexpr const char* kWriteOverlaySubdir = "Game";

// ---------------------------------------------------------------------------------------
// 编码：UTF-8 字符串 ↔ fs::path
// ---------------------------------------------------------------------------------------
fs::path pathFromUtf8(std::string_view s) {
    const std::u8string u(reinterpret_cast<const char8_t*>(s.data()), s.size());
    return fs::path(u);
}

std::string pathToUtf8(const fs::path& p) {
    const std::u8string u = p.u8string();
    return std::string(reinterpret_cast<const char*>(u.data()), u.size());
}

// ---------------------------------------------------------------------------------------
// ASCII 小工具（大小写折叠**只对 ASCII**：日文名没有大小写）
// ---------------------------------------------------------------------------------------
char asciiLowerChar(char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + ('a' - 'A')) : c; }

bool asciiEqualNoCase(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (asciiLowerChar(a[i]) != asciiLowerChar(b[i])) return false;
    }
    return true;
}

bool isAscii(std::string_view s) {
    for (const char c : s) {
        if (static_cast<unsigned char>(c) >= 0x80) return false;
    }
    return true;
}

// 目录索引的**折叠键**：`asciiLowerChar` 逐字节，非 ASCII 原样。
// ★ 与 `asciiEqualNoCase` 是**同一条**规则（那边是逐字节比、这边是把结果做成键 —— 两者必须一致，
//   否则"索引说没有、线性扫描说有"）。⛔ 不用 `std::tolower`（locale 相关）/ ⛔ 不依赖宿主 FS
//   的大小写行为（Windows 与 Linux 必须给出同一个结论）。
std::string foldAsciiKey(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = asciiLowerChar(c);
    return out;
}

// UTF-8 合法性（整串；strict：过短编码 / 代理项 / > U+10FFFF 都不算）。
// ★ 只用来**选解码器**（见 guestPathForLog）——它不是安全校验，也不改变任何解析语义。
bool isValidUtf8(std::string_view s) {
    std::size_t i = 0;
    while (i < s.size()) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (c < 0x80u) {
            ++i;
            continue;
        }
        std::size_t n = 0;  // 续字节个数
        std::uint32_t cp = 0;
        if ((c & 0xE0u) == 0xC0u) {
            n = 1;
            cp = c & 0x1Fu;
        } else if ((c & 0xF0u) == 0xE0u) {
            n = 2;
            cp = c & 0x0Fu;
        } else if ((c & 0xF8u) == 0xF0u) {
            n = 3;
            cp = c & 0x07u;
        } else {
            return false;  // 0x80..0xBF 的孤立续字节 / 0xF8.. 的非法首字节
        }
        if (i + n >= s.size()) return false;  // 截断
        for (std::size_t k = 1; k <= n; ++k) {
            const unsigned char cc = static_cast<unsigned char>(s[i + k]);
            if ((cc & 0xC0u) != 0x80u) return false;
            cp = (cp << 6) | (cc & 0x3Fu);
        }
        if ((n == 1 && cp < 0x80u) || (n == 2 && cp < 0x800u) || (n == 3 && cp < 0x10000u)) return false;
        if (cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) return false;
        i += n + 1;
    }
    return true;
}

std::string normalizeSeps(std::string s) {
    for (char& c : s) {
        if (c == '\\') c = '/';
    }
    return s;
}

void trimLeadingSeps(std::string& s) {
    std::size_t n = 0;
    while (n < s.size() && s[n] == '/') ++n;
    if (n) s.erase(0, n);
}

// 去尾部隔离符（两种都去：guest 文本形式里 `\` 与 `/` 都可能出现）
std::string trimTrailingSeps(std::string s) {
    while (s.size() > 1 && (s.back() == '/' || s.back() == '\\')) s.pop_back();
    return s;
}

bool hasDrive(std::string_view s) {
    return s.size() >= 2 &&
           ((s[0] >= 'A' && s[0] <= 'Z') || (s[0] >= 'a' && s[0] <= 'z')) && s[1] == ':';
}

std::string stripDrive(std::string s) {
    if (hasDrive(s)) s.erase(0, 2);
    return s;
}

// guest 当前目录：`guestCwd()` 空 ⇒ `guestRoot()`（vfs.h 的合同："缺省 = guestRoot"）。
// ★ 为什么不在 ctor 里把 guest_cwd_ 填成 guest_root_：`setGuestRoot` 是 inline 的，调用顺序
//   （先 setGameDir 还是先 setGuestRoot）由装配点决定；延迟取值才不会被那个顺序咬到。
std::string cwdOf(const Vfs& v) {
    if (!v.guestCwd().empty()) return v.guestCwd();
    if (!v.guestRoot().empty()) return v.guestRoot();
    return std::string("C:\\");
}

// `text` 是否以目录形式 `form` 开头（form 之后必须是 '/' 或结尾）
bool prefixIsDir(std::string_view text, std::string_view form) {
    if (form.empty() || text.size() < form.size()) return false;
    if (!asciiEqualNoCase(text.substr(0, form.size()), form)) return false;
    return text.size() == form.size() || text[form.size()] == '/';
}

std::string joinGuest(const std::string& dir, const std::string& rel) {
    if (rel.empty()) return dir;
    std::string base = trimTrailingSeps(dir);
    if (base.empty()) return rel;
    return base + "/" + rel;
}

// =======================================================================================
// ★ guest 根前缀这一档（**唯一**的"剥壳"实现：`isAbsoluteText` / `splitGuestImpl` /
//   `Vfs::resolve` 共用）
//
//   `E:\Games\Eushully\天結\AGE.EXE` ⇒ 余下 `AGE.EXE`（相对 `--game-dir` 根）。
//   · 变体全认：`\` 与 `/`、ASCII 大小写、末尾可有分隔符、盘符可有可无（本模拟器只有一张"盘"，
//     见文件头的边界 3）；
//   · **只认完整段前缀**：`…\Eushully\…` / `…\天結X` / 根的文本只出现在中间（`C:\backup\…`）
//     一律**不**命中 —— ⛔ 不是"路径里含根的某一段就剥"（那会把备份路径 / 中间段当成根）；
//   · ★ 剥出来的余下部分**不是**宿主路径：它还要走 `splitRelativeText`（`..` 归一化 + `[escape]`）
//     与 resolve 的分段解析（大小写不敏感 / overlay / 越界检查）。
// =======================================================================================
bool stripGuestRootPrefix(const Vfs& v, const std::string& text_in, std::string* rest) {
    rest->clear();
    std::string text = stripDrive(normalizeSeps(text_in));
    trimLeadingSeps(text);
    std::string root = stripDrive(trimTrailingSeps(normalizeSeps(v.guestRoot())));
    trimLeadingSeps(root);
    if (root.empty() || !prefixIsDir(text, root)) return false;
    *rest = text.substr(root.size());
    trimLeadingSeps(*rest);
    return true;
}

// guest 文本是不是"绝对路径"（盘符 / 前导分隔符 / guest 根前缀）。
// ★ 复用 stripGuestRootPrefix：根前缀只有这一份实现（两份必然漂）。
bool isAbsoluteText(const Vfs& v, const std::string& text) {
    if (hasDrive(text)) return true;
    if (!text.empty() && text[0] == '/') return true;
    std::string rest;
    return stripGuestRootPrefix(v, text, &rest);
}

// ---------------------------------------------------------------------------------------
// guest 路径 → 段序列（已折叠 `.` / `..`）
// ---------------------------------------------------------------------------------------
bool applySegment(const std::string& seg, const std::string& original, std::vector<std::string>* segs,
                  std::string* error, bool clamp_escape = false) {
    if (seg.empty() || seg == ".") return true;
    if (seg == "..") {
        if (segs->empty()) {
            // clamp_escape：`..` 已经在根上 ⇒ 停在根（GetFullPathName 的文本语义），不是错误
            if (clamp_escape) return true;
            // ★ 日志文本走 guestPathForLog：guest 内存里的 A 版字节是 CP932，
            //   直接写进 UTF-8 的 stderr 会变成 `?V??`（2026-11-05 缺陷单）。
            *error = "[escape] 路径 `" + guestPathForLog(original) + "` 里的 `..` 越出 guest 根（唯一根是 game_dir）";
            return false;
        }
        segs->pop_back();
        return true;
    }
    segs->push_back(seg);
    return true;
}

// 把一段**相对 / 已剥掉根前缀**的文本切成段（折叠 `.` / `..`；`..` 越界 ⇒ `[escape]`）。
// ★ guest 根前缀那一档剥完之后走的就是这里 —— 与相对路径**同一条**代码路径，
//   ⛔ 不许"剥完前缀直接拼宿主路径"。
bool splitRelativeText(const std::string& text, const std::string& original,
                       std::vector<std::string>* segs, std::string* error, bool clamp_escape) {
    segs->clear();
    std::string cur;
    for (std::size_t i = 0; i <= text.size(); ++i) {
        if (i == text.size() || text[i] == '/') {
            if (!applySegment(cur, original, segs, error, clamp_escape)) return false;
            cur.clear();
        } else {
            cur.push_back(text[i]);
        }
    }
    return true;
}

bool splitGuestImpl(const Vfs& v, const std::string& guest_path, std::vector<std::string>* segs,
                    std::string* error, bool clamp_escape) {
    segs->clear();
    // ★ 入口归一（规则见 vfs.h）：guest 内存里的 A 版路径是 CP932 ⇒ 先变成 UTF-8 文本。
    //   之后的所有比较（guest 根前缀 / 大小写 / overlay）都在同一套字节上做。
    const std::string guest = guestPathForLog(guest_path);
    std::string text = normalizeSeps(guest);
    if (text.empty()) text = cwdOf(v);
    if (!isAbsoluteText(v, text)) text = joinGuest(cwdOf(v), text);
    // ★ 拼过 cwd 之后必须再规范化一次：`guestRoot()` / `guestCwd()` 的**文本形式用的是 `\`**
    //   （vfs.h 的缺省根是 `E:\Games\Eushully\天結`）⇒ 不重规范化会得到混合隔离符，
    //   与根前缀的形式比不中，整条相对路径会解析到 game_dir/Games/... 下面。
    text = normalizeSeps(text);
    // ★ ② guest 根前缀（最具体）：`E:\Games\Eushully\天結\A\B` ⇒ `A/B`
    std::string rest;
    if (stripGuestRootPrefix(v, text, &rest)) {
        return splitRelativeText(rest, guest, segs, error, clamp_escape);
    }
    // ④ 相对路径：剥盘符与前导分隔符（本模拟器只有一张"盘"）
    text = stripDrive(text);
    trimLeadingSeps(text);
    return splitRelativeText(text, guest, segs, error, clamp_escape);
}

bool splitGuest(const Vfs& v, const std::string& guest_path, std::vector<std::string>* segs,
                std::string* error) {
    return splitGuestImpl(v, guest_path, segs, error, /*clamp_escape=*/false);
}

// ---------------------------------------------------------------------------------------
// 目录项查询（大小写不敏感的唯一匹配）
//   ★ 结果类型 `SegLookup` 在 vfs.h（`lookupSegmentIndexed` 也用它）。
// ---------------------------------------------------------------------------------------
SegLookup lookupSegment(const fs::path& dir, const std::string& seg, bool exact_only,
                        std::string* real_name, std::string* error) {
    real_name->clear();
    if (seg.empty()) {
        *error = "[invalid] 空路径段";
        return SegLookup::Error;
    }
    // ★ 诊断：段查询次数（每次首选一次精确 stat；未命中后的回退是整目录枚举，另计）。
    if (vfsDiagOn()) g_diag_seg_lookups.fetch_add(1, std::memory_order_relaxed);

    std::error_code ec;
    const fs::path exact = dir / pathFromUtf8(seg);
    if (fs::exists(exact, ec) && !ec) {
        *real_name = seg;
        return SegLookup::Found;
    }
    if (exact_only) return SegLookup::Missing;
    // 非 ASCII 段：只做精确匹配（日文名没有大小写）。
    if (!isAscii(seg)) return SegLookup::Missing;

    ec.clear();  // ← 上面 exists() 可能留下过错误码，别让它干扰下面的枚举
    if (!fs::is_directory(dir, ec) || ec) {
        *error = "[notdir] \"" + pathToUtf8(dir) + "\" 不是可枚举的宿主目录";
        return SegLookup::Error;
    }
    std::vector<std::string> hits;
    if (vfsDiagOn()) g_diag_dir_enums.fetch_add(1, std::memory_order_relaxed);
    fs::directory_iterator it(dir, ec);
    if (ec) {
        *error = "[io] 枚举 \"" + pathToUtf8(dir) + "\" 失败：" + ec.message();
        return SegLookup::Error;
    }

    const fs::directory_iterator end;
    while (it != end) {

        const std::string name = pathToUtf8(it->path().filename());
        if (asciiEqualNoCase(name, seg)) hits.push_back(name);
        it.increment(ec);
        if (ec) {
            *error = "[io] 枚举 \"" + pathToUtf8(dir) + "\" 中断：" + ec.message();
            return SegLookup::Error;
        }
    }
    if (hits.size() > 1) {
        std::sort(hits.begin(), hits.end());
        std::string list;
        for (const std::string& h : hits) {
            if (!list.empty()) list += ", ";
            list += h;
        }
        *error = "[ambiguous] 段 \"" + seg + "\" 在 \"" + pathToUtf8(dir) + "\" 里有多个大小写不敏感候选：[" +
                 list + "] —— 不按目录顺序猜";
        return SegLookup::Error;
    }
    if (hits.size() == 1) {
        *real_name = hits[0];
        return SegLookup::Found;
    }
    return SegLookup::Missing;
}

}  // namespace

// =======================================================================================
// ★ C5：安装树目录索引（口径见 vfs.h 的 public 段与私有段 `DirEntry`）
//
//   为什么有这一层（读数见 `.tmp/reveq/REQ-01M86NP7RNP65YCC4709HZ7AN7/analysis.md`）：
//   `lookupSegment` 每次先做一次精确 stat，**未命中就整目录枚举**（安装树根目录实测 542 项）。
//   引擎的失败探测（633 次 resolve 里 385 次没被负缓存接住）每次都在付那笔枚举（合计 113–122 ms）
//   ⇒ 把"某个目录里有哪些名字"记住**一次**，之后每条段只查表。
//
//   ★ **语义必须逐字等价**（判据 = `tests/file_io.cpp` 的 `vfs-dir-index-parity`：开 / 关两档的
//     `ok / host / error` 三元组逐字节相同）。所以查表的次序与 `lookupSegment` 一模一样：
//       ① 目录项里有**逐字节相同**的名字 ⇒ Found（现有实现的第一条精确 stat 会成功）——
//          零次 stat（这正是索引要省的那一笔）；`real_name` 保留**调用方拼写**（与现有实现一致）。
//       ② 表答不了"这个拼写此刻在不在"（表里没有逐字节相同的名字：可能是刚建出来的名字、
//          或是大小写变体）⇒ 做**现有实现的第一个动作**：一次精确 stat（`fs::status` 一次给出
//          "存在 + 是不是目录"）。★ 这一条让"宿主侧新加 / 只有大小写不同"的路径仍然正确 ——
//          索引只替"枚举"，不替"宿主事实"。
//       ③ 仍未命中 ⇒ 与现有次序完全一致：`exact_only` ⇒ Missing；**非 ASCII** 段 ⇒ Missing
//          （日文名没有大小写 ⇒ 现有实现不枚举）。⚠ 这一步的次序不能动：提前报 `[notdir]` 会把
//          `[notfound]`（码 2）变成 `[notdir]`（码 3）。
//       ④ 目录本身不是可枚举目录 ⇒ `[notdir] "<dir>" 不是可枚举的宿主目录`（原文逐字相同）。
//       ⑤ 折叠桶：多个候选 ⇒ `[ambiguous]`（名字**排序后**列出来，文本逐字相同）；一个候选 ⇒
//          Found + **磁盘拼写**；没有候选 ⇒ Missing（**不枚举** = 那 388 次枚举被消掉的地方）。
//
//   ★ 已知边界（都是"安装树运行期不变"这条既有假设的推论，⛔ 不是新假设）：
//     · 索引建好之后**宿主侧删掉**的文件仍会被 ① 判成存在（表里还有那个名字）；
//     · 宿主侧新加的名字若拼写与调用方**大小写不同**，② 的精确 stat 在大小写敏感的宿主上会失败，
//       于是按旧表回答 ⇒ 少数情况下会漏掉它；
//     · "目录可遍历但不可枚举"（ACL：能按名字 stat、不能列举）时，现有实现能靠精确 stat 命中，
//       而索引在**建表**处就报 `[io]` —— 安装树不需要这种权限形态（本机 542 项全部可读），
//       ⛔ 不为此加分支（AGENTS.md §5.1：不为权限形态写兼容层）。
//     前两条都只在"运行中从外部改安装树"时出现；`--appdata` 缺席时索引整个停用（`dirIndexUsable`）。
// =======================================================================================
const Vfs::DirIndex* Vfs::dirIndexFor(const std::string& dir_host, DirIndexStatus* status,
                                      std::string* error) const {
    *status = DirIndexStatus::Ready;
    const auto cached = install_dir_index_.find(dir_host);
    if (cached != install_dir_index_.end()) return &cached->second;
    const fs::path dir = pathFromUtf8(dir_host);
    // ★ 与 `lookupSegment` 的次序一致：**先**判"能不能枚举"，不能 ⇒ `NotDir`（不是 `[io]`）。
    //   原文是 `if (!fs::is_directory(dir, ec) || ec)` ⇒ 任何 is_directory 失败都按"不是目录"处理。
    std::error_code ec;
    if (!fs::is_directory(dir, ec) || ec) {
        *status = DirIndexStatus::NotDir;
        return nullptr;
    }
    DirIndex table;
    if (vfsDiagOn()) g_diag_dir_enums.fetch_add(1, std::memory_order_relaxed);
    fs::directory_iterator iter(dir, ec);
    if (ec) {
        *status = DirIndexStatus::Error;
        *error = "[io] 枚举 \"" + dir_host + "\" 失败：" + ec.message();
        return nullptr;
    }
    const fs::directory_iterator end;
    while (iter != end) {
        const std::string name = pathToUtf8(iter->path().filename());
        // `is_dir`：Windows 上 `directory_iterator` 的条目自带 `WIN32_FIND_DATA`（不额外 stat）；
        //   POSIX 上 readdir 的 `d_type` 直接给（个别 FS 回 DT_UNKNOWN 时才退化成一次 stat）。
        std::error_code type_ec;
        const bool is_dir = iter->is_directory(type_ec) && !type_ec;
        table[foldAsciiKey(name)].push_back(DirEntry{name, is_dir});
        iter.increment(ec);
        if (ec) {
            *status = DirIndexStatus::Error;
            *error = "[io] 枚举 \"" + dir_host + "\" 中断：" + ec.message();
            return nullptr;
        }
    }
    // ★ 计数记的是**表里真的有多少项**（⛔ 不是"扫过多少项"）：这条读数是"索引有没有把目录整个
    //   记下来"的唯一观察面（`vfs-dir-index-parity` 拿它钉"漏建一项"那类变异 —— 那种错在
    //   大小写不敏感的宿主上不会改变任何 resolve 结论）。
    std::uint64_t entries = 0;
    for (const auto& bucket : table) entries += bucket.second.size();
    dir_index_builds_ += 1;
    dir_index_entries_ += entries;
    return &install_dir_index_.emplace(dir_host, std::move(table)).first->second;
}

SegLookup Vfs::lookupSegmentIndexed(const std::string& dir_host, const std::string& seg,
                                   bool exact_only, bool dir_is_known_dir, std::string* real_name,
                                   bool* real_is_dir, std::string* error) const {
    real_name->clear();
    if (real_is_dir) *real_is_dir = false;
    if (seg.empty()) {
        *error = "[invalid] 空路径段";
        return SegLookup::Error;
    }
    // ★ 诊断：段查询次数（与 `lookupSegment` 同一个计数器；读数里"走索引"看 `pathResolveStats`）。
    if (vfsDiagOn()) g_diag_seg_lookups.fetch_add(1, std::memory_order_relaxed);

    std::lock_guard<std::mutex> lock(dir_index_mu_);
    dir_index_lookups_ += 1;

    // 取表（懒建）。`dir_is_known_dir == false` ⇒ 调用方已经知道这条路径是**文件**（上一段
    // 的 `is_dir`）⇒ `dir/seg` 不可能存在，既不建表也不 stat（与现有实现的两次失败完全等价）。
    const DirIndex* table = nullptr;
    if (dir_is_known_dir) {
        DirIndexStatus status = DirIndexStatus::Ready;
        std::string build_err;
        table = dirIndexFor(dir_host, &status, &build_err);  // 持锁调用（见声明处注释）
        if (status == DirIndexStatus::Error) {
            *error = build_err;
            return SegLookup::Error;
        }
        // NotDir ⇒ table 留空：落到下面"不是可枚举目录"那一支（⛔ 不在这里报，次序见 ③）
    }

    const std::vector<DirEntry>* bucket = nullptr;
    if (table != nullptr) {
        const auto it = table->find(foldAsciiKey(seg));
        if (it != table->end()) bucket = &it->second;
        // ① 逐字节相同的名字 ⇒ Found（零次 stat；`real_name` = 调用方拼写）。
        if (bucket != nullptr) {
            for (const DirEntry& e : *bucket) {
                if (e.real == seg) {
                    *real_name = seg;
                    if (real_is_dir) *real_is_dir = e.is_dir;
                    return SegLookup::Found;
                }
            }
        }
        // ② 表里没有这个拼写 ⇒ 一次精确 stat（现有实现的第一个动作；`status` 一次拿"存在 + 类型"）。
        //    ⚠ 这一笔只落在"大小写变体 / 刚建出来的名字 / 真的不存在"上，正常路径（拼写与磁盘一致）
        //      走的是 ①，一次 stat 都不做。
        std::error_code ec;
        const fs::file_status st = fs::status(pathFromUtf8(dir_host) / pathFromUtf8(seg), ec);
        if (!ec && fs::exists(st)) {
            *real_name = seg;  // ★ 与现有实现一致：精确 stat 成功时 real = **调用方拼写**
            if (real_is_dir) *real_is_dir = fs::is_directory(st);
            return SegLookup::Found;
        }
    }

    // ③ 与现有次序一致：`exact_only` / 非 ASCII 段都**不枚举**，直接 Missing（不写 `error`）。
    if (exact_only) return SegLookup::Missing;
    if (!isAscii(seg)) return SegLookup::Missing;

    // ④ 目录本身不是可枚举目录 ⇒ `[notdir]`（现有实现的 `is_directory` 那一支；⛔ 不是 `[io]`）。
    if (table == nullptr) {
        *error = "[notdir] \"" + dir_host + "\" 不是可枚举的宿主目录";
        return SegLookup::Error;
    }
    // ⑤ 折叠桶（一个都不剩 ⇒ 这条目录里没有任何只差 ASCII 大小写的候选 ⇒ 不枚举直接 Missing）。
    if (bucket == nullptr) return SegLookup::Missing;
    if (bucket->size() > 1) {
        std::vector<std::string> hits;
        hits.reserve(bucket->size());
        for (const DirEntry& e : *bucket) hits.push_back(e.real);
        std::sort(hits.begin(), hits.end());
        std::string list;
        for (const std::string& h : hits) {
            if (!list.empty()) list += ", ";
            list += h;
        }
        *error = "[ambiguous] 段 \"" + seg + "\" 在 \"" + dir_host +
                 "\" 里有多个大小写不敏感候选：[" + list + "] —— 不按目录顺序猜";
        return SegLookup::Error;
    }
    *real_name = (*bucket)[0].real;  // 磁盘拼写（与 `lookupSegment` 的 `hits[0]` 同）
    if (real_is_dir) *real_is_dir = (*bucket)[0].is_dir;
    return SegLookup::Found;
}

void Vfs::setDirIndexEnabled(bool on) {
    if (dir_index_enabled_ == on) return;
    dir_index_enabled_ = on;
    clearDirIndex();  // A/B 两档各自从空表开始（读数不串；也避免"关档期间安装树变了"的旧表）
}

void Vfs::clearDirIndex() {
    std::lock_guard<std::mutex> lock(dir_index_mu_);
    install_dir_index_.clear();
    // ★ 计数一起归零（口径见 vfs.h 的声明处）：A/B 两档的"表里条目数"必须各算各的。
    dir_index_builds_ = 0;
    dir_index_lookups_ = 0;
    dir_index_entries_ = 0;
}

Vfs::PathResolveStats Vfs::pathResolveStats() const {
    PathResolveStats out;
    {
        std::lock_guard<std::mutex> lock(dir_index_mu_);
        out.dir_index_builds = dir_index_builds_;
        out.dir_index_lookups = dir_index_lookups_;
        out.dir_index_entries = dir_index_entries_;
    }
    {
        std::lock_guard<std::mutex> lock(path_cache_mu_);
        out.positive_hits = positive_hits_;
        out.positive_stores = positive_stores_;
    }
    return out;
}

// ★ 成员函数的定义必须落在 `namespace lift` 作用域（⛔ 不能写在匿名 namespace 里）⇒ 上面把匿名
//   namespace 收口了一次，这里重新打开：下面的自由函数继续用。
namespace {

// 结果必须落在根下：逐段比较（路径是我们自己从 game_dir 拼的 ⇒ 精确比较足够）
bool isUnderRoot(const fs::path& root, const fs::path& p) {
    auto r = root.begin();
    auto q = p.begin();
    for (; r != root.end(); ++r, ++q) {
        if (q == p.end()) return false;
        if (*r != *q) return false;
    }
    return true;
}

// ---------------------------------------------------------------------------------------
// 属性 / 时间
// ---------------------------------------------------------------------------------------
std::uint32_t attributesOfStatus(const fs::file_status& st) {
    if (fs::is_directory(st)) return kAttrDirectory;
    std::uint32_t a = kAttrArchive;
    if ((st.permissions() & fs::perms::owner_write) == fs::perms::none) a |= kAttrReadOnly;
    return a;
}

// `file_time_type` → FILETIME 100 ns（自 1601）。
// ★ 近似方式：取**此刻**两个钟的时间点做差（`file_time_type::clock::now()` 与 `system_clock::now()`），
//   把待转换的时间点平移到 system_clock 上。同一进程内平移量是常数 ⇒ 同一批文件之间的**相对**
//   顺序/间隔是准的；**绝对值**只保证"和宿主 mtime 一致"，不保证跨机器 / 跨时刻可复现
//   （plan §8.3 的确定性要求只覆盖 guest 可见的时间源 = 虚拟时钟；文件时间戳属宿主事实）。
std::int64_t fileTime100ns(fs::file_time_type t) {
    using hundred_ns = std::chrono::duration<std::int64_t, std::ratio<1, 10000000>>;
    const auto now_file = fs::file_time_type::clock::now();
    const auto now_sys = std::chrono::system_clock::now();
    const auto delta = t - now_file;
    const auto sys = now_sys + std::chrono::duration_cast<std::chrono::system_clock::duration>(delta);
    return std::chrono::duration_cast<hundred_ns>(sys.time_since_epoch()).count() + kFileTimeEpochDelta;
}

// ---------------------------------------------------------------------------------------
// 通配符（`*` / `?` / `*.*`）
// ---------------------------------------------------------------------------------------
std::size_t utf8CharLen(unsigned char c) {
    if (c < 0x80) return 1;
    if ((c & 0xE0) == 0xC0) return 2;
    if ((c & 0xF0) == 0xE0) return 3;
    if ((c & 0xF8) == 0xF0) return 4;
    return 1;  // 非法首字节：按单字节走（不会更坏）
}

bool matchImpl(std::string_view p, std::string_view s) {
    std::size_t pi = 0;
    std::size_t si = 0;
    std::size_t star = std::string_view::npos;
    std::size_t mark = 0;
    while (si < s.size()) {
        if (pi < p.size() && p[pi] == '?') {
            const std::size_t n = utf8CharLen(static_cast<unsigned char>(s[si]));
            if (si + n > s.size()) return false;
            ++pi;
            si += n;
        } else if (pi < p.size() && p[pi] == '*') {
            star = pi++;
            mark = si;
        } else if (pi < p.size() && asciiLowerChar(p[pi]) == asciiLowerChar(s[si])) {
            ++pi;
            ++si;
        } else if (star != std::string_view::npos) {
            pi = star + 1;
            si = ++mark;
        } else {
            return false;
        }
    }
    while (pi < p.size() && p[pi] == '*') ++pi;
    return pi == p.size();
}

bool wildcardMatch(const std::string& pat, const std::string& name) {
    if (pat == "*.*") return true;  // Windows 语义：`*.*` 匹配全部（含没有扩展名的）
    if (matchImpl(pat, name)) return true;
    // Windows 语义：尾部 `.*` 可省（`foo.*` 也匹配 `foo`）
    if (pat.size() >= 2 && pat.compare(pat.size() - 2, 2, ".*") == 0) {
        return matchImpl(std::string_view(pat).substr(0, pat.size() - 2), name);
    }
    return false;
}

}  // namespace

// ★ 诊断（`LIFT_VFS_TIMING=1`）：口径见 vfs.h 的 `VfsDiagCounters`。
bool vfsDiagOn() {
    static const bool on = std::getenv("LIFT_VFS_TIMING") != nullptr;
    return on;
}

VfsDiagCounters vfsDiagCounters() {
    VfsDiagCounters c;
    c.segment_lookups = g_diag_seg_lookups.load(std::memory_order_relaxed);
    c.dir_enumerations = g_diag_dir_enums.load(std::memory_order_relaxed);
    c.negative_hits = g_diag_neg_hits.load(std::memory_order_relaxed);
    return c;
}

// =======================================================================================
// guest 路径文本的编码归一（规则见 vfs.h；**解析入口与日志共用这一条规则**）
// =======================================================================================
std::string guestPathForLog(std::string_view guest_path) {
    if (guest_path.empty()) return std::string();
    // 已经是 UTF-8（Vfs 内部口径 / 宿主侧文本，含纯 ASCII）⇒ 原样。
    if (isValidUtf8(guest_path)) return std::string(guest_path);
    // 否则按 guest 内存里的 A 版字节（CP932）解；非法字节按 Windows 的宽松口径跳过
    // （"跳过并计数"在解码器里做；这里只要一行可读的日志文本 ⇒ 不另记）。
    return utf16ToUtf8(cp932ToWide(guest_path));
}

// =======================================================================================
// 宿主文件时间 / stat
//   · Windows：SDL_GetPathInfo 的 create_time 就是 ftCreationTime；
//   · macOS：SDL 的 POSIX 实现把 **ctime** 当 create_time（实测 3.4.18：create == ctime == mtime），
//     所以这里用 `stat` 的 `st_birthtimespec`（用户 2026-11-04 口径：有 birthtime 就用，否则回退 ctime）；
//   · 其它 POSIX：没有可移植的 birthtime ⇒ 接受 SDL 的 ctime 回退。
// =======================================================================================
// SDL_Time（自 1970 起的纳秒）→ FILETIME（100 ns 自 1601）。
// ★ 0 表示"这个文件系统不提供该时间" ⇒ 按 Windows 文档留 FILETIME 0，⛔ 不编一个 1970。
// ★ 两个消费者共用这一份：`hostFileTimes`（GetFileTime）与 `hostFileInfo`（内容缓存的校验 stat）。
static std::uint64_t sdlTimeToWindows100ns(SDL_Time t) {
    if (t <= 0) return 0;
    Uint32 lo = 0;
    Uint32 hi = 0;
    SDL_TimeToWindows(t, &lo, &hi);
    return (static_cast<std::uint64_t>(hi) << 32) | lo;
}

bool hostFileTimes(const std::string& host_path, HostFileTimes* out) {
    if (!out) return false;
    const auto toWindows100ns = &sdlTimeToWindows100ns;
#if defined(__APPLE__)
    struct stat st{};
    if (::stat(host_path.c_str(), &st) != 0) return false;
    auto nsOf = [](const struct timespec& t) -> SDL_Time {
        return static_cast<SDL_Time>(t.tv_sec) * 1000000000ll + static_cast<SDL_Time>(t.tv_nsec);
    };
    out->create_100ns = toWindows100ns(nsOf(st.st_birthtimespec));
    out->access_100ns = toWindows100ns(nsOf(st.st_atimespec));
    out->write_100ns = toWindows100ns(nsOf(st.st_mtimespec));
    return true;
#else
    SDL_PathInfo info{};
    if (!SDL_GetPathInfo(host_path.c_str(), &info)) return false;
    out->create_100ns = toWindows100ns(info.create_time);
    out->access_100ns = toWindows100ns(info.access_time);
    out->write_100ns = toWindows100ns(info.modify_time);
    return true;
#endif
}

// 一次宿主 stat：size + write time（100 ns），且只在"它是普通文件"时成功。
bool hostFileInfo(const std::string& host_path, std::uint64_t* size, std::uint64_t* write_100ns) {
    if (host_path.empty()) return false;
#if defined(__APPLE__)
    // ★ macOS 的时间口径与 `hostFileTimes` 保持一致（`st_mtimespec`，不是 SDL 的 ctime）。
    struct stat st{};
    if (::stat(host_path.c_str(), &st) != 0) return false;
    if (!S_ISREG(st.st_mode)) return false;
    const SDL_Time ns = static_cast<SDL_Time>(st.st_mtimespec.tv_sec) * 1000000000ll +
                        static_cast<SDL_Time>(st.st_mtimespec.tv_nsec);
    if (size) *size = static_cast<std::uint64_t>(st.st_size);
    if (write_100ns) *write_100ns = sdlTimeToWindows100ns(ns);
    return true;
#else
    SDL_PathInfo info{};
    if (!SDL_GetPathInfo(host_path.c_str(), &info)) return false;
    if (info.type != SDL_PATHTYPE_FILE) return false;
    if (size) *size = static_cast<std::uint64_t>(info.size);
    if (write_100ns) *write_100ns = sdlTimeToWindows100ns(info.modify_time);
    return true;
#endif
}

// 宿主 UTF-8 路径 → FILE*。Windows 必须走宽字符版（见 vfs.h 的说明）。
std::FILE* openHostFileUtf8(const std::string& host_path, const char* mode) {
#if defined(_WIN32)
    const std::wstring wp = pathFromUtf8(host_path).wstring();
    const std::wstring wm(mode, mode + std::strlen(mode));
    std::FILE* fp = nullptr;
    if (::_wfopen_s(&fp, wp.c_str(), wm.c_str()) != 0) return nullptr;
    return fp;
#else
    return std::fopen(host_path.c_str(), mode);
#endif
}

// =======================================================================================
// guest 特殊目录 / 环境块（唯一文本真源；见 vfs.h 的说明）
// =======================================================================================
const char* guestUserProfileText() { return "C:\\Users\\Amayui"; }
const char* guestAppDataText() { return "C:\\Users\\Amayui\\AppData\\Roaming"; }
const char* guestLocalAppDataText() { return "C:\\Users\\Amayui\\AppData\\Local"; }
const char* guestDocumentsText() { return "C:\\Users\\Amayui\\Documents"; }

std::string guestTempDirText() {
    std::string s = guestLocalAppDataText();
    s += "\\Temp";
    return s;
}

// 有序 `NAME=VALUE`（大小写不敏感的字典序 = 确定性）。⛔ 不读宿主环境：同一台机器上重跑
// 必须逐字节相同（A4），宿主的 LOCALAPPDATA / USERNAME 一律不进 guest。
std::vector<std::string> guestEnvironment(bool have_appdata) {
    std::vector<std::string> out;
    auto add = [&out](const char* name, const std::string& value) {
        out.push_back(std::string(name) + "=" + value);
    };
    // AppData 派生的四项：只有 --appdata 存在时才给（两个视图说同一件事，见 vfs.h）。
    if (have_appdata) {
        add("APPDATA", guestAppDataText());
    }
    add("COMSPEC", "C:\\Windows\\System32\\cmd.exe");
    add("HOMEDRIVE", "C:");
    add("HOMEPATH", "\\Users\\Amayui");
    if (have_appdata) {
        add("LOCALAPPDATA", guestLocalAppDataText());
    }
    // PATH 只放 `.`：本模拟器没有 system32 / Windows 目录（所有盘符都映射到 --game-dir），
    // 放一串宿主路径只会造出"能查但打不开"的假象。CRT 只用它找 DLL，`.` 是安全的最小值。
    add("PATH", ".");
    add("SystemDrive", "C:");
    // SystemRoot / windir 是 Windows 的**同义**两项（历史原因两边都有），值必须一致；
    // 它们指向 `C:\Windows` ⇒ 经 VFS 落到 game_dir\Windows（本模拟器没有那棵树 ⇒ 打不开是响亮的）。
    add("SystemRoot", "C:\\Windows");
    if (have_appdata) {
        add("TEMP", guestTempDirText());
        add("TMP", guestTempDirText());
    }
    add("USERPROFILE", guestUserProfileText());
    add("windir", "C:\\Windows");
    return out;
}

std::string guestEnvironmentText(bool have_appdata) {
    const std::vector<std::string> items = guestEnvironment(have_appdata);
    std::string out;
    for (const std::string& s : items) {
        if (!out.empty()) out += ';';
        out += s;
    }
    return out;
}

// =======================================================================================
// Vfs
// =======================================================================================
void Vfs::setGameDir(const std::string& host_dir) {
    invalidatePathCache();  // C6：根变了 ⇒ 所有旧解析结论作废
    clearDirIndex();        // C5：索引的键是宿主目录文本 ⇒ 换了根，旧表一条都不能留
    if (host_dir.empty()) {
        game_dir_.clear();
        guest_cwd_.clear();
        guest_cwd_set_ = false;
        return;
    }
    std::error_code ec;
    fs::path p = fs::absolute(pathFromUtf8(host_dir), ec);
    if (ec) p = pathFromUtf8(host_dir);
    p = p.lexically_normal();
    // 去掉尾部隔离符（保留 "C:\" 这种根）
    if (p != p.root_path() && !p.has_filename()) p = p.parent_path();
    game_dir_ = pathToUtf8(p);
    // ★ 2026-11-05：**不再**在这里清 `game_dir/.lift-tmp` —— 那是对 `--game-dir`（安装树）的写。
    //   临时目录的落点已改成 `<--appdata>/Local/Temp`（见 setAppDataDir / guestTempDirText）。
}

void Vfs::setBundleDir(const std::string& host_dir) {
    // ★ 读侧 bundle 层（发行方只读件）：启动期一次性 setter（与 `setDirIndexEnabled` 同一条纪律）。
    //   正 / 负解析缓存**不把 bundle 目录放进键** ⇒ 靠"只设一次 + 换代"保证旧结论作废；
    //   若将来允许运行期改，必须重新评估 `NegativeKey` 的字段（见 vfs.h）。
    invalidatePathCache();
    if (host_dir.empty()) {
        bundle_dir_.clear();
        return;
    }
    // 规范化照 `setGameDir`：绝对化（词法；⛔ 不 realpath）、`lexically_normal`、去尾分隔符。
    std::error_code ec;
    fs::path p = fs::absolute(pathFromUtf8(host_dir), ec);
    if (ec) p = pathFromUtf8(host_dir);
    p = p.lexically_normal();
    if (p != p.root_path() && !p.has_filename()) p = p.parent_path();
    bundle_dir_ = pathToUtf8(p);
}

void Vfs::setAppDataDir(const std::string& host_dir) {
    invalidatePathCache();  // C6：影子根 / 特殊目录映射都变了；而且下面会清 Temp
    app_data_dir_ = host_dir;
    if (app_data_dir_.empty()) return;
    // ★ A4（逐字节可复现）：清掉上一轮的 Temp。`GetTempFileNameA(uUnique=0)` 从 0 起找空号 ⇒
    //   目录跨运行累积会让同一条命令第二次拿到不同序号（返回路径 / trace 都会变）。
    //   这是本模拟器**自有**的伪造 AppData，删它不影响任何真实数据；失败只影响确定性。
    //   ⛔ 不要把它指向真实用户目录：这里会连同 `<appdata>/Local/Temp` 一起清掉（`--appdata`
    //   的语义就是"可丢弃的伪造根"）。
    //   ★ **不动** `<--appdata>/Game`（写覆盖层的影子目录）：那里是引擎写出来的存档 / 配置，
    //   与 Temp 的"可丢弃"正相反 —— 清掉它等于每次启动丢存档。
    std::error_code ec;
    fs::remove_all(pathFromUtf8(app_data_dir_) / "Local" / "Temp", ec);
}

std::string Vfs::shadowRoot() const {
    if (app_data_dir_.empty()) return std::string();
    return pathToUtf8((pathFromUtf8(app_data_dir_) / pathFromUtf8(kWriteOverlaySubdir)).lexically_normal());
}

std::string Vfs::writeOverlayDir() const { return shadowRoot(); }

bool Vfs::isWriteOverlayPath(const std::string& host_path) const {
    const std::string root = shadowRoot();
    if (root.empty() || host_path.empty()) return false;
    const fs::path sroot = pathFromUtf8(root);
    return isUnderRoot(sroot, pathFromUtf8(host_path).lexically_normal());
}

bool Vfs::isInstallTreePath(const std::string& host_path) const {
    if (game_dir_.empty() || host_path.empty()) return false;
    return isUnderRoot(pathFromUtf8(game_dir_).lexically_normal(),
                       pathFromUtf8(host_path).lexically_normal());
}

std::string Vfs::guestExePath() const {
    std::string root = guest_root_;
    while (root.size() > 1 && (root.back() == '\\' || root.back() == '/')) root.pop_back();
    if (root.empty()) root = "C:";
    if (root.size() == 2 && root[1] == ':') root += '\\';  // "C:" → "C:\"
    if (root.back() != '\\') root += '\\';
    return root + "AGE.EXE";
}

void Vfs::setExeOverlay(const std::string& guest_path, const std::string& host_path,
                        const std::string& sha256) {
    invalidatePathCache();  // C6：overlay 只影响"正结论"，但换 overlay 是配置变化 ⇒ 一起作废
    overlay_guest_.clear();
    overlay_host_.clear();
    overlay_sha256_.clear();
    if (guest_path.empty() || host_path.empty()) return;
    overlay_guest_ = absoluteGuest(guest_path);
    for (char& c : overlay_guest_) {
        if (c == '/') c = '\\';  // guest 世界用反斜杠（日志 / toGuest 的反解都按这个形态）
    }
    overlay_host_ = host_path;
    overlay_sha256_ = sha256;
}

bool Vfs::matchesOverlay(const std::string& guest_path) const {
    if (overlay_guest_.empty()) return false;
    const std::string canon = normalizeSeps(absoluteGuest(guest_path));
    return !canon.empty() && asciiEqualNoCase(canon, normalizeSeps(overlay_guest_));
}


void Vfs::setGuestCwd(const std::string& guest_path) {
    invalidatePathCache();  // C6：相对路径的落点变了
    guest_cwd_ = absoluteGuest(guest_path);
    guest_cwd_set_ = true;
    // `guest_cwd_set_` 只表达"调用方显式设过"（缺省值口径见 cwdOf）；读一次免得它变成
    // "只写不读的私有字段"（-Wunused-private-field 会响）。
    (void)guest_cwd_set_;
}

namespace {
// P0 的伪造 AppData 前缀：guest 看到的仍是 Windows 形状，宿主落到 --appdata。
// ★ 文本来自 vfs.h 的**唯一真源**（与 env 块 / SHGetSpecialFolderPathA 同一份；⛔ 不再各写一份）。
struct SpecialRoot {
    std::string guest;  // 归一化成 `/` 的形式（前缀比较用）
    const char* sub;    // --appdata 下的子目录
};
const std::vector<SpecialRoot>& specialRoots() {
    static const std::vector<SpecialRoot> kRoots = {
        {normalizeSeps(guestAppDataText()), "Roaming"},
        {normalizeSeps(guestLocalAppDataText()), "Local"},
        {normalizeSeps(guestDocumentsText()), "Documents"},
    };
    return kRoots;
}
}  // namespace

// =======================================================================================
// 写覆盖层的脚手架（口径见 vfs.h 文件上方）
//   ★ `installPathForSegments` 是**旧的唯一解析**（resolve / resolveForWrite / find 共用）；
//     `shadowPathForSegments` / `shadowExistingForSegments` 是影子的解析。
//   ⛔ shim 不许自己拼宿主路径 —— 影子目录的落点只在这里决定。
// =======================================================================================
bool Vfs::matchSpecialDir(const std::string& guest, std::string* sub, std::string* rest,
                          std::string* guest_form) const {
    const std::string text = normalizeSeps(guest);
    for (const SpecialRoot& sr : specialRoots()) {
        if (!prefixIsDir(text, sr.guest)) continue;
        if (sub) *sub = sr.sub;
        if (rest) *rest = text.substr(sr.guest.size());
        if (guest_form) *guest_form = sr.guest;
        return true;
    }
    return false;
}

bool Vfs::installPathForSegments(const std::vector<std::string>& segs, bool must_exist,
                                 bool resolve_case, std::string* host_path,
                                 std::string* error) const {
    if (host_path) host_path->clear();
    const fs::path root = pathFromUtf8(game_dir_);
    fs::path cur = root;
    std::string err;
    // ★ C5：目录索引（`--vfs-dir-index 0` 关掉，供 A/B 与守卫）。两档的结果必须**逐字节**相同 ——
    //   关档时走的就是原来的逐段 `lookupSegment`（= 参照实现）。
    //   ⚠ 索引只在"安装树只读"这条前提成立时可用（没有 `--appdata` 时安装树就是写目标，
    //     建出来的表会被引擎自己的写弄脏 ⇒ `dirIndexUsable()`）。
    const bool use_index = dirIndexUsable();
    // `cur` 是不是目录：根按定义是（若它其实不是，第一次建表就报 `[notdir]`，与现有实现同）；
    //   之后每一段用索引给出的 `is_dir`（**文件** ⇒ 下一段不可能存在 ⇒ 省掉建表与 stat）。
    bool cur_is_dir = true;
    for (std::size_t i = 0; i < segs.size(); ++i) {
        const bool last = (i + 1 == segs.size());
        // `resolve_case == false` 只影响**最后一段**（父目录仍要做大小写匹配）
        const bool exact_only = last && !resolve_case;
        std::string real;
        SegLookup r = SegLookup::Missing;
        if (use_index) {
            bool real_is_dir = false;
            r = lookupSegmentIndexed(pathToUtf8(cur), segs[i], exact_only, cur_is_dir, &real,
                                     &real_is_dir, &err);
            if (r == SegLookup::Found) cur_is_dir = real_is_dir;
        } else {
            r = lookupSegment(cur, segs[i], exact_only, &real, &err);
        }
        if (r == SegLookup::Error) {
            if (error) *error = err;
            return false;
        }
        if (r == SegLookup::Found) {
            cur /= pathFromUtf8(real);
            continue;
        }
        // 找不到：只有"最后一段 + 允许不存在"才保留调用方拼写（创建新文件用）
        if (!last || must_exist) {
            if (error) {
                // ★ tag 分开：**中间**段缺失 = 目录部分不存在 ⇒ shim 映射成 ERROR_PATH_NOT_FOUND(3)；
                //   **最后**一段缺失 = 文件不存在 ⇒ ERROR_FILE_NOT_FOUND(2)。与 Win32 的区分一致。
                *error = std::string(last ? "[notfound]" : "[notdir]") + " 段 \"" + segs[i] + "\" 在 \"" +
                         pathToUtf8(cur) + "\" 里不存在";
            }
            return false;
        }
        cur /= pathFromUtf8(segs[i]);
    }

    const fs::path normalized = cur.lexically_normal();
    if (!isUnderRoot(root.lexically_normal(), normalized)) {
        if (error) *error = "[escape] 解析结果 \"" + pathToUtf8(normalized) + "\" 不在 game_dir 之下";
        return false;
    }
    if (!normalized.is_absolute()) {
        if (error) *error = "[invalid] 解析结果不是宿主绝对路径";
        return false;
    }
    if (host_path) *host_path = pathToUtf8(normalized);
    return true;
}

bool Vfs::shadowPathForSegments(const std::vector<std::string>& segs, bool create_dirs,
                                std::string* host_path, std::string* error) const {
    if (host_path) host_path->clear();
    const std::string root_text = shadowRoot();
    if (root_text.empty()) {
        if (error) *error = "[appdata] 写覆盖层需要 --appdata，但当前为空";
        return false;
    }
    const fs::path sroot = pathFromUtf8(root_text);
    fs::path cur = sroot;
    std::error_code ec;
    if (create_dirs) {
        if (!fs::is_directory(cur, ec)) {
            ec.clear();
            if (!fs::create_directories(cur, ec) || ec) {
                if (error) {
                    *error = "[io] 影子目录 \"" + root_text + "\" 建不出来：" +
                             (ec ? ec.message() : std::string("宿主拒绝"));
                }
                return false;
            }
            // ★ C6 失效点：影子根**真的**建出来了 ⇒ 存在性变了。
            //   ⚠ 只在真的创建时 +1 代：`create_dirs=true` 但目录早已存在（写已有的存档 / 配置）
            //   不构成变化 —— 无条件 +1 会让写密集的帧把负缓存整片冲掉（实测窗口内 143 代）。
            invalidatePathCache();
        }
    }
    fs::path install_cur = pathFromUtf8(game_dir_).lexically_normal();
    for (std::size_t i = 0; i < segs.size(); ++i) {
        const bool last = (i + 1 == segs.size());
        ec.clear();
        if (!fs::is_directory(cur, ec)) {
            // 影子这边这条路径还没有（create_dirs=false 的删 / 改名 / 改属性）：
            // 余下段按调用方拼写直接拼上，交给调用方判存在性（⛔ 这里不建目录）。
            for (; i < segs.size(); ++i) cur /= pathFromUtf8(segs[i]);
            break;
        }
        std::string real;
        std::string err;
        const SegLookup r = lookupSegment(cur, segs[i], /*exact_only=*/false, &real, &err);
        if (r == SegLookup::Error) {
            if (error) *error = err;
            return false;
        }
        std::string name;
        if (r == SegLookup::Found) {
            name = real;
        } else if (!last) {
            // 目录按需创建：名字优先沿用安装树那边的实际拼写（Windows 大小写不敏感；这样
            // `find()` 里影子项与安装树项不会变成两个名字），安装树也没有才用调用方拼写。
            name = segs[i];
            std::string ireal;
            std::string ierr;
            if (lookupSegment(install_cur, segs[i], /*exact_only=*/false, &ireal, &ierr) == SegLookup::Found) {
                name = ireal;
            }
        } else {
            name = segs[i];  // 新文件：保留调用方拼写
        }
        cur /= pathFromUtf8(name);
        if (!last) {
            install_cur /= pathFromUtf8(name);
            if (create_dirs) {
                ec.clear();
                if (!fs::is_directory(cur, ec)) {
                    ec.clear();
                    if (!fs::create_directory(cur, ec) || ec) {
                        if (error) {
                            *error = "[io] 影子子目录 \"" + pathToUtf8(cur) + "\" 建不出来：" +
                                     (ec ? ec.message() : std::string("宿主拒绝"));
                        }
                        return false;
                    }
                    // ★ C6 失效点：影子子目录**真的**建出来了（已存在不 +1 代）。
                    invalidatePathCache();
                }
            }
        }
    }
    const fs::path normalized = cur.lexically_normal();
    if (!isUnderRoot(sroot.lexically_normal(), normalized)) {
        if (error) *error = "[escape] 影子解析结果不在 --appdata 之下";
        return false;
    }
    if (host_path) *host_path = pathToUtf8(normalized);
    return true;
}

bool Vfs::shadowExistingForSegments(const std::vector<std::string>& segs, std::string* host_path,
                                    std::string* error) const {
    if (host_path) host_path->clear();
    const std::string root_text = shadowRoot();
    if (root_text.empty()) return false;
    fs::path cur = pathFromUtf8(root_text);
    std::error_code ec;
    if (!fs::is_directory(cur, ec)) return false;  // 影子目录还不存在 ⇒ 影子这边没有
    for (const std::string& seg : segs) {
        if (!fs::is_directory(cur, ec)) return false;  // 中间是文件 ⇒ 影子这边没有这条路径
        std::string real;
        std::string err;
        const SegLookup r = lookupSegment(cur, seg, /*exact_only=*/false, &real, &err);
        if (r == SegLookup::Error) {
            if (error) *error = err;
            return false;
        }
        if (r == SegLookup::Missing) return false;
        cur /= pathFromUtf8(real);
    }
    if (host_path) *host_path = pathToUtf8(cur.lexically_normal());
    return true;
}

bool Vfs::bundleExistingForSegments(const std::vector<std::string>& segs, bool exact_only,
                                    std::string* host_path, std::string* error) const {
    if (host_path) host_path->clear();
    if (bundle_dir_.empty()) return false;
    const fs::path broot = pathFromUtf8(bundle_dir_).lexically_normal();
    fs::path cur = broot;
    std::error_code ec;
    // 与影子同一条语义：**整条路径存在**才算（中间是文件 / 目录不存在 ⇒ 这一层没有）。
    // 第一圈同时覆盖"bundle 根不是目录"（包没铺出来）⇒ 当作这一层没有，⛔ 不报错。
    for (std::size_t i = 0; i < segs.size(); ++i) {
        if (!fs::is_directory(cur, ec)) return false;
        const bool last = (i + 1 == segs.size());
        std::string real;
        std::string err;
        const SegLookup r = lookupSegment(cur, segs[i], last && exact_only, &real, &err);
        if (r == SegLookup::Error) {
            if (error) *error = err;
            return false;
        }
        if (r == SegLookup::Missing) return false;
        cur /= pathFromUtf8(real);
    }
    const fs::path normalized = cur.lexically_normal();
    if (!isUnderRoot(broot, normalized)) {
        if (error) *error = "[escape] bundle 解析结果 \"" + pathToUtf8(normalized) + "\" 不在 bundle 根之下";
        return false;
    }
    if (host_path) *host_path = pathToUtf8(normalized);
    return true;
}

bool Vfs::resolveBundleFile(const std::string& rel, std::string* host_path,
                            std::string* error) const {
    if (host_path) host_path->clear();
    if (error) error->clear();
    if (bundle_dir_.empty()) {
        if (error) *error = "[bundle] bundle 未启用（bundle_dir 为空）";
        return false;
    }
    // `\` / `/` 都收（清单里可能出现两种写法；`rel` 的 schema 已拒绝绝对 / 空段 / `..`）。
    const std::string text = normalizeSeps(rel);
    std::vector<std::string> segs;
    std::string err;
    if (!splitRelativeText(text, rel, &segs, &err, /*clamp_escape=*/false)) {
        if (error) *error = err;
        return false;
    }
    if (segs.empty()) {
        if (error) *error = "[invalid] bundle 相对路径为空";
        return false;
    }
    std::string bundle_err;
    if (bundleExistingForSegments(segs, /*exact_only=*/false, host_path, &bundle_err)) return true;
    if (!bundle_err.empty()) {
        if (error) *error = bundle_err;
        return false;
    }
    // 不存在：给 listing 一句人读的话（内部 Missing 分支没有 error，这一句由本函数补）。
    if (error) *error = "[notfound] bundle 里没有 \"" + rel + "\"";
    return false;
}

// =======================================================================================
// C6 / C8：路径解析缓存（键 / 失效口径见 vfs.h 的 `invalidatePathCache` 与私有段的
//          `NegativeEntry` / `PositiveEntry`）
//   ★ **两张表、同一把键、同一代**：
//     · 负表（C6）只存**失败**结论（完整错误串：shim 靠 tag 映射 Win32 错误码）；
//     · 正表（C8）只存**成功**时解析出来的宿主路径（⛔ 不是内容 —— 内容是 C7 的另一件事；
//       ⛔ 也不是"存在性"：路径只由段序列决定）。
//     · 失效只有一条路：`invalidatePathCache()` 的 `++path_cache_gen_`。两张表各自在**查找时**
//       用代做比较，旧代条目就地 erase（⛔ 不 O(n) 清表、⛔ 不需要知道"改的是哪条路径"）。
//   ★ 为什么正表现在值得做：C5 的目录索引把命中路径的"2–3 次精确 stat"也拿掉了 ⇒ 正结论的
//     重复探测剩下的成本就是两次哈希（读数与顺序裁决见
//     `.tmp/reveq/REQ-01M86NP7RNP65YCC4709HZ7AN7/analysis.md`）。
//   ★ **写后读**是这条路径唯一的正确性风险面：影子新建 / copy-up / 删除 / 改名 / 配置变化之后
//     必须换代（失效点清单见 vfs.h 的 `invalidatePathCache`）；漏一个 ⇒ 正表会把旧路径 /
//     旧结论继续答出去（`vfs-resolve-cache-parity` 的写后读那一段就是钉这个）。
// =======================================================================================
std::size_t Vfs::NegativeKeyHash::operator()(const NegativeKey& key) const {
    // 段序列逐项混入（FNV-1a 变体）；两个开关最后折进去。⛔ 不依赖段数 / 指针，跨对象可复现。
    std::size_t h = static_cast<std::size_t>(1469598103934665603ull);
    const std::size_t prime = static_cast<std::size_t>(1099511628211ull);
    for (const std::string& s : key.segs) {
        for (const char c : s) {
            h ^= static_cast<unsigned char>(c);
            h *= prime;
        }
        h ^= 0x1Fu;  // 段分隔（只用于散列；相等性由 operator== 判，碰撞不会串结论）
        h *= prime;
    }
    h ^= key.must_exist ? 0x2u : 0x3u;
    h *= prime;
    h ^= key.resolve_case ? 0x5u : 0x7u;
    return h;
}

void Vfs::invalidatePathCache() const {
    // ★ 这里**只**换代：正 / 负两张表都在查找时按代淘汰（⛔ 别在这里顺手清表 —— 那会变成
    //   O(条目数) 的代价，而换代点在一个窗口里能到上百次）。⚠ 目录索引**不**跟代走：
    //   它的失效条件是"安装树被改"，而写覆盖层启用时安装树按合同只读（见 `dirIndexUsable`）。
    std::lock_guard<std::mutex> lock(path_cache_mu_);
    ++path_cache_gen_;
}

bool Vfs::lookupNegative(const std::vector<std::string>& segs, bool must_exist, bool resolve_case,
                         std::string* host_path, std::string* error) const {
    const PathKey key{segs, must_exist, resolve_case};
    std::lock_guard<std::mutex> lock(path_cache_mu_);
    const auto it = negative_cache_.find(key);
    if (it == negative_cache_.end()) return false;
    if (it->second.gen != path_cache_gen_) {
        // 影子 / AppData 被改过 ⇒ 这条结论可能已经过期（⛔ 不拿旧结论回答）。
        negative_cache_.erase(it);
        return false;
    }
    if (host_path) host_path->clear();
    if (error) *error = it->second.error;
    // ★ 诊断：负缓存命中（"贵的是失败探测"那条结论的读数面）。
    if (vfsDiagOn()) g_diag_neg_hits.fetch_add(1, std::memory_order_relaxed);
    return true;
}

void Vfs::rememberNegative(const std::vector<std::string>& segs, bool must_exist,
                           bool resolve_case, const std::string& error) const {
    PathKey key{segs, must_exist, resolve_case};
    std::lock_guard<std::mutex> lock(path_cache_mu_);
    if (negative_cache_.size() >= kMaxNegativeEntries) negative_cache_.clear();  // 有界内存
    negative_cache_[std::move(key)] = NegativeEntry{path_cache_gen_, error};
}

bool Vfs::lookupPositive(const std::vector<std::string>& segs, bool must_exist, bool resolve_case,
                         std::string* host_path) const {
    if (!positive_cache_enabled_) return false;  // 关档（守卫的 A/B）：⛔ 不查也不写
    const PathKey key{segs, must_exist, resolve_case};
    std::lock_guard<std::mutex> lock(path_cache_mu_);
    const auto it = positive_cache_.find(key);
    if (it == positive_cache_.end()) return false;
    if (it->second.gen != path_cache_gen_) {
        // ★ 写后读的红线：影子 / AppData 被改过 ⇒ 这条宿主路径可能已经不是"先影子再安装树"
        //   该走的那一条了（⛔ 不拿旧结论回答）。
        positive_cache_.erase(it);
        return false;
    }
    positive_hits_ += 1;
    if (host_path) *host_path = it->second.host;
    return true;
}

void Vfs::rememberPositive(const std::vector<std::string>& segs, bool must_exist,
                           bool resolve_case, const std::string& host_path) const {
    if (!positive_cache_enabled_) return;
    PathKey key{segs, must_exist, resolve_case};
    std::lock_guard<std::mutex> lock(path_cache_mu_);
    if (positive_cache_.size() >= kMaxPositiveEntries) positive_cache_.clear();  // 有界内存
    positive_cache_[std::move(key)] = PositiveEntry{path_cache_gen_, host_path};
    positive_stores_ += 1;
}

bool Vfs::resolve(const std::string& guest_path, std::string* host_path, std::string* error,
                  bool must_exist, bool resolve_case, VfsAccess access) const {

    if (host_path) host_path->clear();
    if (error) error->clear();
    if (!ready()) {
        if (error) *error = "[ready] game_dir 未设置（--game-dir 是唯一根）";
        return false;
    }
    if (guest_path.empty()) {
        if (error) *error = "[invalid] 空路径";
        return false;
    }
    // ★ 入口归一（规则见 vfs.h）：guest 内存里的 A 版路径是 CP932 字节 ⇒ 变成 UTF-8 文本。
    //   从这里往下只有**一套字节**（UTF-8）在比较 / 打印 —— 这既让 `E:\Games\Eushully\天結\…`
    //   的根前缀能剥（2026-11-05 缺陷单：CP932 与 UTF-8 的 `天結` 字节不同 ⇒ 剥不掉 ⇒
    //   `[notdir] 段 "Games"`），也让日志不再把 CP932 字节写进 UTF-8 流。
    const std::string guest = guestPathForLog(guest_path);
    // ★ ① overlay（只对**一个**文件）：命中 ⇒ 宿主路径直接是真正在跑的那份字节。
    //   命中时打一行日志：来源 + sha256 前 8 位（用户 2026-11-05 口径；这是**唯一**一条
    //   "Vfs 自己打日志"的路径 —— 它足够罕见，而且必须能从日志里看见走的是哪一份）。
    //   ★ 写覆盖层上线后：**只有读**走这里 —— 写要进影子（⛔ 绝不让写把正在跑的拆壳件换掉）。
    if (access == VfsAccess::Read && matchesOverlay(guest)) {
        char prefix[] = "[vfs] overlay: ";
        logAt(LogLevel::Info, LogVfs, prefix,
              "guest \"%s\" ⇒ \"%s\"（来源：--exe 拆壳件；sha256 前 8 位 %s）",
              guest.c_str(), overlay_host_.c_str(),
              overlay_sha256_.empty() ? "-" : overlay_sha256_.substr(0, 8).c_str());
        if (host_path) *host_path = overlay_host_;
        return true;
    }

    std::string err;
    std::vector<std::string> segs;

    // ★ ② guest 根前缀（**最具体**，先于 appdata 与相对路径）：`<guest_root>\…` ⇒ `--game-dir` 根。
    //   ★ 剥完之后**必须**再走一遍分段解析（大小写不敏感 / `..` 归一化 / overlay / `[escape]`）——
    //     这里只把"根之后的余下文本"交给 splitRelativeText，⛔ 不直接拼宿主路径。
    std::string root_rel;
    const bool rooted = stripGuestRootPrefix(*this, guest, &root_rel);
    std::string special_sub;
    std::string special_rest;
    std::string special_form;
    if (!rooted && matchSpecialDir(guest, &special_sub, &special_rest, &special_form)) {
        // ★ ③ 特殊目录（--appdata）：匹配固定的 guest 前缀，剩余段落到 appdata/<sub>。
        if (app_data_dir_.empty()) {
            if (error) *error = std::string("[appdata] 特殊目录 \"") + special_form +
                                "\" 需要 --appdata，但当前为空";
            return false;
        }
        std::vector<std::string> ssegs;
        std::string seg_err;
        if (!splitRelativeText(special_rest, guest, &ssegs, &seg_err, /*clamp_escape=*/false)) {
            if (error) *error = seg_err;
            return false;
        }
        const fs::path sroot = (pathFromUtf8(app_data_dir_) / pathFromUtf8(special_sub)).lexically_normal();
        fs::path scur = sroot;
        std::string serr;
        for (std::size_t i = 0; i < ssegs.size(); ++i) {
            const bool last = (i + 1 == ssegs.size());
            std::string real;
            const SegLookup r = lookupSegment(scur, ssegs[i], last && !resolve_case, &real, &serr);
            if (r == SegLookup::Error) {
                if (error) *error = serr;
                return false;
            }
            if (r == SegLookup::Found) {
                scur /= pathFromUtf8(real);
                continue;
            }
            if (!last || must_exist) {
                if (error) *error = std::string(last ? "[notfound]" : "[notdir]") + " 段 \"" + ssegs[i] +
                                    "\" 在 \"" + pathToUtf8(scur) + "\" 里不存在";
                return false;
            }
            scur /= pathFromUtf8(ssegs[i]);
        }
        const fs::path snorm = scur.lexically_normal();
        if (!isUnderRoot(sroot, snorm)) {
            if (error) *error = "[escape] AppData 解析结果不在 --appdata 之下";
            return false;
        }
        if (host_path) *host_path = pathToUtf8(snorm);
        return true;
    }
    if (rooted) {
        if (!splitRelativeText(root_rel, guest, &segs, &err, /*clamp_escape=*/false)) {
            if (error) *error = err;
            return false;
        }
    } else if (!splitGuest(*this, guest, &segs, &err)) {
        // ★ ④ 相对路径（相对 guest cwd；缺省 = guest 根）。
        if (error) *error = err;
        return false;
    }

    // ★ C6：**读**的负解析缓存（只在写覆盖层启用时；口径见 vfs.h 的 `invalidatePathCache`）。
    //   ★ 位置刻意放在段序列之后：`segs` 已折叠 `.` / `..` / 分隔符 / guest 根前缀 / cwd
    //     ⇒ 键相同 ⇒ 后面的解析路径完全相同 ⇒ 不存在"同一个键走出两个结论"。
    //   ⛔ 没有 `--appdata` 时**不缓存**：那时安装树就是写目标（vfs.h 的旧行为），
    //     "安装树只读"这个失效前提不成立 ⇒ 宁可慢，不拿可能过期的负结论回答。
    const bool cacheable = writeOverlayEnabled() && !segs.empty() && access == VfsAccess::Read;
    if (cacheable) {
        // ★ C8：**正表先查**。命中的是"这条段序列上次解析出来的宿主路径" —— 它只由段序列决定
        //   （影子 / 安装树的先后已经在**上一轮**算过；写覆盖层的任何变化都会换代 ⇒ 不会拿旧序）。
        if (lookupPositive(segs, must_exist, resolve_case, host_path)) return true;
        if (lookupNegative(segs, must_exist, resolve_case, host_path, error)) return false;
    }

    // ★ 写覆盖层（vfs.h 文件上方）：写 ⇒ 影子（父目录按需创建）；读 ⇒ **整条**影子路径存在才命中。
    //   ★ 空段（guest 根本身）不查影子：根目录是"影子 ∪ 安装树"的合并视图，不是一张宿主目录；
    //     它的合并由 `find()` 做，单个路径读（属性 / 是否是目录）用安装树根就够了。
    if (writeOverlayEnabled() && !segs.empty()) {
        if (access == VfsAccess::Write) {
            return shadowPathForSegments(segs, /*create_dirs=*/true, host_path, error);
        }
        std::string shadow_host;
        std::string shadow_err;
        if (shadowExistingForSegments(segs, &shadow_host, &shadow_err)) {
            // ★ C8 存正结论：影子命中也要存 —— 否则"影子里的存档被反复打开"永远走不到缓存。
            if (cacheable) rememberPositive(segs, must_exist, resolve_case, shadow_host);
            if (host_path) *host_path = shadow_host;
            return true;
        }
        if (!shadow_err.empty()) {
            if (cacheable) rememberNegative(segs, must_exist, resolve_case, shadow_err);
            if (error) *error = shadow_err;
            return false;
        }
    }

    // ★ 读侧 bundle 层（发行方只读件）：**影子之后、安装树之前**。
    //   整条路径存在才命中（与影子同一条语义）；不存在 ⇒ 回落安装树，⛔ 不报错。
    //   `access == Write` 一次都不进这一支（写目标永远在影子里；bundle 只能当 copy-up 的
    //   内容来源，见 `resolveForWrite`）。
    if (access == VfsAccess::Read && bundleEnabled() && !segs.empty()) {
        std::string bundle_host;
        std::string bundle_err;
        if (bundleExistingForSegments(segs, /*exact_only=*/!resolve_case, &bundle_host, &bundle_err)) {
            if (cacheable) rememberPositive(segs, must_exist, resolve_case, bundle_host);
            if (host_path) *host_path = bundle_host;
            return true;
        }
        if (!bundle_err.empty()) {
            if (cacheable) rememberNegative(segs, must_exist, resolve_case, bundle_err);
            if (error) *error = bundle_err;
            return false;
        }
    }

    // 安装树这一支是**失败**的主来源；成功也要存（C8）。
    //   ★ 调用方可能没要 `error`，但缓存要错误串 ⇒ 用局部兜底。
    std::string local_err;
    std::string* errp = error != nullptr ? error : &local_err;
    //   ★ `must_exist=false` 的成功同样要存：那是"拼出来的宿主路径"（末段可能还不存在），
    //     它只由段序列决定 ⇒ 存它是安全的（`PositiveEntry` 的注释）。
    std::string local_host;
    std::string* hostp = host_path != nullptr ? host_path : &local_host;
    const bool ok = installPathForSegments(segs, must_exist, resolve_case, hostp, errp);
    if (cacheable) {
        if (ok) {
            rememberPositive(segs, must_exist, resolve_case, *hostp);
        } else {
            rememberNegative(segs, must_exist, resolve_case, *errp);
        }
    }
    return ok;
}

bool Vfs::resolveForWrite(const std::string& guest_path, std::string* host_path,
                          bool* install_tree, std::string* error, const VfsWriteOptions& opts) const {

    if (host_path) host_path->clear();
    if (install_tree) *install_tree = false;
    if (error) error->clear();
    if (!ready()) {
        if (error) *error = "[ready] game_dir 未设置（--game-dir 是唯一根）";
        return false;
    }
    if (guest_path.empty()) {
        if (error) *error = "[invalid] 空路径";
        return false;
    }
    const std::string guest = guestPathForLog(guest_path);

    std::string root_rel;
    const bool rooted = stripGuestRootPrefix(*this, guest, &root_rel);
    std::string special_sub;
    std::string special_rest;
    std::string special_form;
    if (!rooted && matchSpecialDir(guest, &special_sub, &special_rest, &special_form)) {
        // AppData 特殊目录：本来就写 `--appdata` ⇒ 走原映射（没有 --appdata 会响亮失败）。
        // `install_tree=false`：那是**可写**的 appdata，不是只读安装树。
        return resolve(guest, host_path, error, /*must_exist=*/false, /*resolve_case=*/true);
    }

    std::vector<std::string> segs;
    std::string err;
    if (rooted) {
        if (!splitRelativeText(root_rel, guest, &segs, &err, /*clamp_escape=*/false)) {
            if (error) *error = err;
            return false;
        }
    } else if (!splitGuest(*this, guest, &segs, &err)) {
        if (error) *error = err;
        return false;
    }

    if (!writeOverlayEnabled()) {
        // ★ 没有 `--appdata`：**保持旧行为**（写仍落安装树）。`install_tree=true` 让调用方知道
        //   "这是只读来源"，并按 vfs.h 的口径**每次写打一行警告**（⛔ 不静默写安装树）。
        //   ★ **必须显式传 `VfsAccess::Write`**：默认的 `Read` 会命中读侧 bundle 层 ⇒
        //     把 bundle 当写目标（删除 / 改名会真的动到发行方只读件）。
        if (install_tree) *install_tree = true;
        return resolve(guest, host_path, error, /*must_exist=*/false, /*resolve_case=*/true,
                       VfsAccess::Write);
    }

    std::string shadow;
    if (!shadowPathForSegments(segs, opts.create_parents, &shadow, &err)) {
        if (error) *error = err;
        return false;
    }
    std::error_code ec;
    const bool shadow_exists = fs::exists(pathFromUtf8(shadow), ec) && !ec;

    if (!shadow_exists) {
        // 影子里还没有 ⇒ 找**只读来源**，顺序 = **bundle → 安装树**：
        //   · 目录 ⇒ 返回来源路径 + install_tree（调用方按"目标是目录 / 已存在"处理）；
        //   · 文件 + copy_up ⇒ 从来源复制进影子（读改写不丢内容；来源一个字节都不动）；
        //   · 文件 + 不 copy_up ⇒ 返回来源路径 + install_tree（只读；删除 / 改名 / 建目录拒绝）。
        //   ★ bundle 是**发行方只读件**：它只能当 copy-up 的内容来源，⛔ 永远不当写目标。
        //     只在 bundle 里命中的路径返回 `install_tree=true` ⇒ 复用 shim 既有的
        //     ACCESS_DENIED / ALREADY_EXISTS 判据（⛔ 绝不能因为 bundle 不是 game_dir 就放行写它）。
        std::string source;
        bool source_is_dir = false;
        bool source_is_file = false;
        bool have_source = false;
        // ① bundle
        if (bundleEnabled()) {
            std::string bundle_host;
            std::string bundle_err;
            if (bundleExistingForSegments(segs, /*exact_only=*/false, &bundle_host, &bundle_err)) {
                std::error_code bec;
                const fs::path bp = pathFromUtf8(bundle_host);
                source_is_dir = fs::is_directory(bp, bec) && !bec;
                bec.clear();
                source_is_file = fs::is_regular_file(bp, bec) && !bec;
                if (source_is_dir || source_is_file) {
                    source = bundle_host;
                    have_source = true;
                }
            } else if (!bundle_err.empty()) {
                // 歧义 / IO：读侧本来也会响亮失败 ⇒ 写侧照样失败（⛔ 不静默挑一个来源）。
                if (error) *error = bundle_err;
                return false;
            }
        }
        // ② 安装树
        if (!have_source) {
            std::string install;
            std::string ierr;
            if (installPathForSegments(segs, /*must_exist=*/false, /*resolve_case=*/true, &install,
                                       &ierr)) {
                std::error_code sec;
                const fs::path ip = pathFromUtf8(install);
                source_is_dir = fs::is_directory(ip, sec) && !sec;
                sec.clear();
                source_is_file = fs::is_regular_file(ip, sec) && !sec;
                if (source_is_dir || source_is_file) {
                    source = install;
                    have_source = true;
                }
            }
        }
        if (have_source) {
            if (source_is_dir) {
                if (install_tree) *install_tree = true;
                if (host_path) *host_path = source;
                return true;
            }
            if (source_is_file && opts.copy_up) {
                if (!opts.create_parents) {
                    // copy-up 自己需要父目录（`OPEN_EXISTING` 的写打开不会要求 create_parents）
                    if (!shadowPathForSegments(segs, /*create_dirs=*/true, &shadow, &err)) {
                        if (error) *error = err;
                        return false;
                    }
                }
                std::error_code cec;
                fs::copy_file(pathFromUtf8(source), pathFromUtf8(shadow),
                              fs::copy_options::overwrite_existing, cec);
                if (cec) {
                    if (error) {
                        *error = "[io] copy-up 到影子失败（\"" + shadow + "\"）：" + cec.message();
                    }
                    return false;
                }
                // ★ C6 失效点：copy-up 让"只在只读来源里"的路径变成影子文件 ⇒ 旧的负结论作废。
                //   （上面的 `shadowPathForSegments(create_dirs)` 可能已经 +1 代；多一次只是保守。）
                invalidatePathCache();
            } else if (source_is_file) {
                if (install_tree) *install_tree = true;
                if (host_path) *host_path = source;
                return true;
            }
        }
    }
    if (host_path) *host_path = shadow;
    return true;
}

bool Vfs::toGuest(const std::string& host_path, std::string* guest_path) const {
    if (guest_path) guest_path->clear();
    if (!ready() || host_path.empty()) return false;
    const fs::path p0 = pathFromUtf8(host_path).lexically_normal();
    // ★ overlay 的反解：宿主上那份拆壳件在 guest 眼里就是 `…\AGE.EXE`
    if (!overlay_host_.empty()) {
        const fs::path oh = pathFromUtf8(overlay_host_).lexically_normal();
        if (oh == p0) {
            if (guest_path) *guest_path = overlay_guest_;
            return true;
        }
    }
    // ★ 写覆盖层的反解：影子里写出来的文件，在 guest 眼里仍是 `<guest 根>\<相对路径>`。
    //   放在 appdata 特殊目录之前（影子是 `<--appdata>/Game`，不属于 Roaming/Local/Documents 三档，
    //   但先比更直观：Guest 世界只有"游戏目录"这一种解释）。
    if (!app_data_dir_.empty()) {
        const fs::path sroot = pathFromUtf8(shadowRoot());
        if (isUnderRoot(sroot, p0)) {
            std::string rel;
            auto q = p0.begin();
            for (auto r = sroot.begin(); r != sroot.end(); ++r) ++q;
            for (; q != p0.end(); ++q) {
                const std::string part = pathToUtf8(*q);
                if (part.empty()) continue;
                if (!rel.empty()) rel += '\\';
                rel += part;
            }
            const std::string base = guestRoot().empty() ? std::string("C:\\") : guestRoot();
            if (guest_path) *guest_path = rel.empty() ? base : (trimTrailingSeps(base) + "\\" + rel);
            return true;
        }
        for (const SpecialRoot& sr : specialRoots()) {
            const fs::path sroot = (pathFromUtf8(app_data_dir_) / pathFromUtf8(sr.sub)).lexically_normal();
            if (!isUnderRoot(sroot, p0)) continue;
            std::string rel;
            auto q = p0.begin();
            for (auto r = sroot.begin(); r != sroot.end(); ++r) ++q;
            for (; q != p0.end(); ++q) {
                const std::string part = pathToUtf8(*q);
                if (part.empty()) continue;
                if (!rel.empty()) rel += '\\';
                rel += part;
            }
            if (guest_path) *guest_path = rel.empty() ? std::string(sr.guest)
                                                      : (std::string(sr.guest) + "\\" + rel);
            return true;
        }
    }
    const fs::path root = pathFromUtf8(game_dir_).lexically_normal();
    const fs::path p = pathFromUtf8(host_path).lexically_normal();
    if (!isUnderRoot(root, p)) return false;

    std::string rel;
    auto q = p.begin();
    for (auto r = root.begin(); r != root.end(); ++r) ++q;  // 跳过根前缀（已比过）
    for (; q != p.end(); ++q) {
        const std::string part = pathToUtf8(*q);
        if (part.empty()) continue;
        if (!rel.empty()) rel += '\\';
        rel += part;
    }
    const std::string base = guestRoot().empty() ? std::string("C:\\") : guestRoot();
    if (guest_path) *guest_path = rel.empty() ? base : (trimTrailingSeps(base) + "\\" + rel);
    return true;
}

bool Vfs::find(const std::string& guest_pattern, std::vector<HostDirEntry>* out,
               std::string* error) const {
    if (out) out->clear();
    if (error) error->clear();
    if (!ready()) {
        if (error) *error = "[ready] game_dir 未设置（--game-dir 是唯一根）";
        return false;
    }
    // ★ 入口归一（规则见 vfs.h）：A 版字节（CP932）⇒ UTF-8；日志也用它 ⇒ 不会把 CP932 打进 stderr。
    const std::string shown_pattern = guestPathForLog(guest_pattern);
    const std::string pat = normalizeSeps(shown_pattern);
    if (pat.empty()) {
        if (error) *error = "[invalid] 空的通配符模式";
        return false;
    }
    const std::size_t slash = pat.find_last_of('/');
    const std::string dir_part = (slash == std::string::npos) ? std::string() : pat.substr(0, slash);
    const std::string last = (slash == std::string::npos) ? pat : pat.substr(slash + 1);
    if (last.empty()) {
        if (error) *error = "[invalid] 通配符模式 \"" + shown_pattern + "\" 以路径分隔符结尾";
        return false;
    }
    if (last == "." || last == "..") {
        if (error) *error = "[invalid] 通配符模式段不能是 \".\" / \"..\"（\"" + shown_pattern + "\"）";
        return false;
    }
    if (last.find("**") != std::string::npos) {
        if (error) *error = "[invalid] 不支持 `**`（只实现 `*` / `?` / `*.*`）：\"" + shown_pattern + "\"";
        return false;
    }

    // 目录部分必须存在（相对路径相对 guest cwd）
    const std::string dir_guest = dir_part.empty() ? cwdOf(*this) : dir_part;
    std::string err;

    // ★ 读侧合并（vfs.h 文件上方）：读目录 = **影子 ∪ bundle ∪ 安装树**（同名优先级
    //   **exe overlay > 影子 > bundle > 安装树**）。只有"非 AppData 特殊目录"的游戏树路径才合并
    //   —— AppData 本来就只落 --appdata。bundle 关闭时保留原来的单侧 / 双侧分支逐字不动。
    const std::string dir_text = guestPathForLog(dir_guest);
    std::string special_sub;
    std::string special_rest;
    std::string special_form;
    const bool special_dir = matchSpecialDir(dir_text, &special_sub, &special_rest, &special_form);
    const bool shadow_merge = writeOverlayEnabled() && !special_dir;
    const bool bundle_merge = bundleEnabled() && !special_dir;
    const bool merge = shadow_merge || bundle_merge;

    std::string dir_host;         // 安装树里的同一目录（可能不存在 ⇒ 空）
    std::string shadow_dir;       // 影子里的同一目录（可能不存在 ⇒ 空）
    std::string bundle_dir_host;  // bundle 里的同一目录（可能不存在 ⇒ 空）
    std::string install_err;
    std::error_code ec;
    if (merge) {
        std::vector<std::string> dir_segs;
        std::string root_rel;
        bool segs_ok = true;
        if (stripGuestRootPrefix(*this, dir_text, &root_rel)) {
            segs_ok = splitRelativeText(root_rel, dir_text, &dir_segs, &err, /*clamp_escape=*/false);
        } else {
            segs_ok = splitGuest(*this, dir_text, &dir_segs, &err);
        }
        if (!segs_ok) {
            if (error) *error = err;
            return false;
        }
        if (dir_segs.empty()) {
            if (shadow_merge) {
                const std::string sroot = shadowRoot();
                std::error_code sec;
                if (!sroot.empty() && fs::is_directory(pathFromUtf8(sroot), sec) && !sec) shadow_dir = sroot;
            }
            if (bundle_merge) {
                std::error_code bec;
                if (fs::is_directory(pathFromUtf8(bundle_dir_), bec) && !bec) {
                    bundle_dir_host = bundle_dir_;
                }
            }
        } else {
            if (shadow_merge) {
                std::string serr;
                if (shadowExistingForSegments(dir_segs, &shadow_dir, &serr)) {
                    std::error_code sec;
                    if (!fs::is_directory(pathFromUtf8(shadow_dir), sec) || sec) shadow_dir.clear();
                } else if (!serr.empty()) {
                    if (error) *error = serr;
                    return false;
                }
            }
            if (bundle_merge) {
                std::string berr;
                if (bundleExistingForSegments(dir_segs, /*exact_only=*/false, &bundle_dir_host, &berr)) {
                    std::error_code bec;
                    if (!fs::is_directory(pathFromUtf8(bundle_dir_host), bec) || bec) {
                        bundle_dir_host.clear();
                    }
                } else if (!berr.empty()) {
                    if (error) *error = berr;
                    return false;
                }
            }
        }
        if (installPathForSegments(dir_segs, /*must_exist=*/true, /*resolve_case=*/true, &dir_host,
                                   &install_err)) {
            std::error_code iec;
            if (!fs::is_directory(pathFromUtf8(dir_host), iec) || iec) dir_host.clear();
        } else {
            dir_host.clear();
        }
        if (dir_host.empty() && shadow_dir.empty() && bundle_dir_host.empty()) {
            // 所有合并侧都没有这个目录：沿用旧口径的错误（安装树的 tag / 哪一段）
            if (error) {
                if (!install_err.empty()) {
                    *error = install_err;
                } else {
                    const char* sides = (shadow_merge && bundle_merge)
                                            ? "影子 / bundle / 安装树"
                                            : (bundle_merge ? "bundle 与安装树" : "影子与安装树");
                    *error = "[notdir] 目录 \"" + dir_text + "\" 在" + sides + "里都不存在";
                }
            }
            return false;
        }
    } else {
        if (!resolve(dir_guest, &dir_host, &err, /*must_exist=*/true, /*resolve_case=*/true)) {
            if (error) *error = err;
            return false;
        }
        if (!fs::is_directory(pathFromUtf8(dir_host), ec) || ec) {
            if (error) *error = "[notdir] \"" + dir_host + "\" 不是目录";
            return false;
        }
    }

    // ★ overlay：枚举到被覆盖的那个文件时，size / 时间 / 属性必须取**真正在跑的那份字节**
    //   （否则 `FindFirstFileA` 与 `GetFileSize` 给出两个答案，引擎的版本 / 大小判断前后矛盾）。
    const std::string overlay_name = hasExeOverlay() ? baseName(overlayGuestPath()) : std::string();
    auto isOverlayEntry = [&](const std::string& name) {
        if (overlay_name.empty() || !asciiEqualNoCase(name, overlay_name)) return false;
        return matchesOverlay(absoluteGuest(dir_guest) + "\\" + name);
    };
    auto fillFromOverlayHost = [this](HostDirEntry* e) {
        e->size = 0;
        e->attributes = 0;
        const fs::path hp = pathFromUtf8(overlayHostPath());
        std::error_code c;
        const auto sz = fs::file_size(hp, c);
        if (!c) e->size = static_cast<std::uint64_t>(sz);
        c.clear();
        const fs::file_status st = fs::status(hp, c);
        if (!c) e->attributes = attributesOfStatus(st);
        c.clear();
        HostFileTimes t;
        if (hostFileTimes(overlayHostPath(), &t)) {
            e->create_time_100ns = t.create_100ns;
            e->access_time_100ns = t.access_100ns;
            e->write_time_100ns = t.write_100ns;
        } else {
            const auto wt = fs::last_write_time(hp, c);
            if (!c) {
                const auto tt = static_cast<std::uint64_t>(fileTime100ns(wt));
                e->create_time_100ns = tt;
                e->access_time_100ns = tt;
                e->write_time_100ns = tt;
            }
        }
    };
    bool overlay_seen = false;

    // 枚举一个宿主目录（`install_side` 才处理 exe overlay 的"读真字节"规则）
    auto enumerate = [&](const std::string& host_dir, bool install_side,
                         std::vector<HostDirEntry>* dst) -> bool {
        if (host_dir.empty()) return true;
        std::error_code e0;
        fs::directory_iterator it(pathFromUtf8(host_dir), e0);
        if (e0) {
            if (error) *error = "[io] 枚举 \"" + host_dir + "\" 失败：" + e0.message();
            return false;
        }
        const fs::directory_iterator end;
        auto next = [&]() -> bool {
            it.increment(e0);
            if (e0) {
                if (error) *error = "[io] 枚举 \"" + host_dir + "\" 中断：" + e0.message();
                return false;
            }
            return true;
        };
        while (it != end) {
            const fs::path& p = it->path();
            const std::string name = pathToUtf8(p.filename());
            if (!wildcardMatch(last, name)) {
                if (!next()) return false;
                continue;
            }
            std::error_code ec2;
            HostDirEntry e;
            e.name = name;
            e.is_dir = it->is_directory(ec2) && !ec2;
            ec2.clear();
            e.is_file = it->is_regular_file(ec2) && !ec2;
            if (!e.is_dir && !e.is_file) {  // 只返回文件 / 目录（FIFO / 设备 / 断链不返回）
                if (!next()) return false;
                continue;
            }
            if (install_side && isOverlayEntry(name)) {
                e.is_dir = false;
                e.is_file = true;
                fillFromOverlayHost(&e);
                overlay_seen = true;
                dst->push_back(std::move(e));
                if (!next()) return false;
                continue;
            }
            if (e.is_file) {
                std::error_code ec3;
                const auto sz = it->file_size(ec3);
                if (!ec3) e.size = static_cast<std::uint64_t>(sz);
            }
            std::error_code ec4;
            const fs::file_status st = it->status(ec4);
            if (!ec4) e.attributes = attributesOfStatus(st);
            ec4.clear();
            // 三个时间取宿主真值（SDL3）；失败才退回 mtime 近似（三值相同）
            HostFileTimes times;
            if (hostFileTimes(pathToUtf8(p), &times)) {
                e.create_time_100ns = times.create_100ns;
                e.access_time_100ns = times.access_100ns;
                e.write_time_100ns = times.write_100ns;
            } else {
                const auto wt = it->last_write_time(ec4);
                if (!ec4) {
                    const auto t = static_cast<std::uint64_t>(fileTime100ns(wt));
                    e.create_time_100ns = t;
                    e.access_time_100ns = t;
                    e.write_time_100ns = t;
                }
            }
            dst->push_back(std::move(e));
            if (!next()) return false;
        }
        return true;
    };

    std::vector<HostDirEntry> merged;
    std::vector<HostDirEntry> install_entries;
    std::vector<HostDirEntry> bundle_entries;
    std::vector<HostDirEntry> shadow_entries;
    if (!enumerate(dir_host, /*install_side=*/true, &install_entries)) return false;

    // ★ overlay：`--game-dir` 下**没有**这个文件时（只有 overlay 那一份存在），枚举仍要能看见它
    //   （否则 `FindFirstFileA("…\*.EXE")` 与 `CreateFileA("…\AGE.EXE")` 会给出相反的答案）。
    if (!overlay_seen && !overlay_name.empty() && wildcardMatch(last, overlay_name) &&
        matchesOverlay(absoluteGuest(dir_guest) + "\\" + overlay_name)) {
        HostDirEntry e;
        e.name = overlay_name;
        e.is_dir = false;
        e.is_file = true;
        fillFromOverlayHost(&e);
        install_entries.push_back(std::move(e));
    }

    // ★ 同名（ASCII 大小写不敏感）判定：三侧合并共用一份（⛔ 不按宿主目录顺序拼）。
    auto sameName = [](const std::string& a, const std::string& b) {
        return a.size() == b.size() && asciiEqualNoCase(a, b);
    };
    if (merge) {
        merged = std::move(install_entries);
        // ① bundle 覆盖安装树（bundle 是发行方只读件，必须压过玩家安装根里的旧同名文件）。
        //   ★ exe overlay 优先级更高：同名且命中 overlay 的那一项**不从 bundle 覆盖**
        //     （overlay 的 size / 时间已经在 install 侧的 `fillFromOverlayHost` 里取过真字节）。
        if (bundle_merge) {
            if (!enumerate(bundle_dir_host, /*install_side=*/false, &bundle_entries)) return false;
            for (HostDirEntry& be : bundle_entries) {
                if (!overlay_name.empty() && sameName(be.name, overlay_name) &&
                    matchesOverlay(absoluteGuest(dir_guest) + "\\" + be.name)) {
                    continue;
                }
                merged.erase(std::remove_if(merged.begin(), merged.end(),
                                            [&](const HostDirEntry& ie) { return sameName(ie.name, be.name); }),
                             merged.end());
                merged.push_back(std::move(be));
            }
        }
        // ② 影子最后覆盖（影子是引擎自己写的东西，优先级最高）。
        if (shadow_merge) {
            if (!enumerate(shadow_dir, /*install_side=*/false, &shadow_entries)) return false;
            for (HostDirEntry& se : shadow_entries) {
                merged.erase(std::remove_if(merged.begin(), merged.end(),
                                            [&](const HostDirEntry& ie) { return sameName(ie.name, se.name); }),
                             merged.end());
                merged.push_back(std::move(se));
            }
        }
    } else {
        merged = std::move(install_entries);
    }

    // ★ 虚拟只读文件（vfs.h 的同名段）：并入**最后**一层 ⇒ 同名时虚拟优先。
    //   ⛔ 不参与 overlay / 影子 / bundle 的优先级（那三层语义一行不动）；虚拟层只覆盖"同一条路径"。
    if (!virtual_files_.empty()) {
        const std::string dir_key = foldVirtualKey(absoluteGuest(dir_guest));
        for (const auto& [key, vf] : virtual_files_) {
            (void)key;
            if (vf.dir_key != dir_key) continue;
            if (!wildcardMatch(last, vf.name)) continue;
            merged.erase(std::remove_if(merged.begin(), merged.end(), [&](const HostDirEntry& e) {
                             return sameName(e.name, vf.name);
                         }),
                         merged.end());
            HostDirEntry e;
            e.name = vf.name;
            e.is_file = true;
            e.size = vf.bytes != nullptr ? vf.bytes->size() : 0;
            e.attributes = kAttrArchive;
            merged.push_back(std::move(e));
        }
    }

    // ★ 确定性：永远排序后返回（UTF-8 字节序）；⛔ 不依赖宿主的目录顺序
    std::sort(merged.begin(), merged.end(),
              [](const HostDirEntry& a, const HostDirEntry& b) { return a.name < b.name; });
    if (out) *out = std::move(merged);
    return true;
}

bool Vfs::isDirectory(const std::string& guest_path) const {
    std::string host;
    std::string err;
    if (!resolve(guest_path, &host, &err, /*must_exist=*/true, /*resolve_case=*/true)) return false;
    std::error_code ec;
    return fs::is_directory(pathFromUtf8(host), ec) && !ec;
}

bool Vfs::isFile(const std::string& guest_path) const {
    if (hasVirtualFile(guest_path)) return true;
    std::string host;
    std::string err;
    if (!resolve(guest_path, &host, &err, /*must_exist=*/true, /*resolve_case=*/true)) return false;
    std::error_code ec;
    return fs::is_regular_file(pathFromUtf8(host), ec) && !ec;
}

// =======================================================================================
// 虚拟只读文件（口径见 vfs.h 的同名段）
// =======================================================================================
std::string Vfs::foldVirtualKey(const std::string& absolute_text) {
    std::string out;
    out.reserve(absolute_text.size());
    for (char c : absolute_text) {
        if (c == '/') c = '\\';
        out.push_back(asciiLowerChar(c));
    }
    return out;
}

std::string Vfs::virtualKeyFor(const std::string& guest_path) const {
    return foldVirtualKey(absoluteGuest(guest_path));
}

bool Vfs::mountVirtualFile(const std::string& guest_path, std::vector<std::uint8_t> bytes,
                           std::string* error) {
    if (error) error->clear();
    if (guest_path.empty()) {
        if (error) *error = "[invalid] 虚拟文件路径为空";
        return false;
    }
    const std::string abs = absoluteGuest(guest_path);
    const std::string key = foldVirtualKey(abs);
    const std::string name = baseName(abs);
    if (name.empty()) {
        if (error) *error = "[invalid] 虚拟文件路径没有文件名：\"" + abs + "\"";
        return false;
    }
    VirtualFileEntry entry;
    entry.name = name;
    entry.dir_key = foldVirtualKey(parentGuest(abs));
    entry.bytes = std::make_shared<const std::vector<std::uint8_t>>(std::move(bytes));
    virtual_files_[key] = std::move(entry);
    // 旧代的正 / 负解析结论可能把这条路径记成"不存在" ⇒ 必须换代。
    invalidatePathCache();
    return true;
}

bool Vfs::virtualFile(const std::string& guest_path,
                      std::shared_ptr<const std::vector<std::uint8_t>>* bytes) const {
    const auto it = virtual_files_.find(virtualKeyFor(guest_path));
    if (it == virtual_files_.end()) return false;
    if (bytes != nullptr) *bytes = it->second.bytes;
    return true;
}

bool Vfs::hasVirtualFile(const std::string& guest_path) const {
    return virtual_files_.find(virtualKeyFor(guest_path)) != virtual_files_.end();
}

void Vfs::clearVirtualFiles() {
    virtual_files_.clear();
    invalidatePathCache();
}


std::string Vfs::absoluteGuest(const std::string& guest_path) const {
    if (guest_path.empty()) return guestRoot();
    std::vector<std::string> segs;
    std::string err;
    if (!splitGuest(*this, guest_path, &segs, &err)) {
        // 逃出根 / 非法：原样返回（调用方的 resolve 会给出明确失败，⛔ 不在这里悄悄改写成根）
        return guest_path;
    }
    std::string out = guestRoot();
    if (out.empty()) out = "C:";
    for (const std::string& s : segs) {
        out += '\\';
        out += s;
    }
    return out;
}

// ★ 这两个是给日志 / 诊断用的**文本**函数：保持调用方给的隔离符（`\` 仍写 `\`），
//   只去掉尾部隔离符；⛔ 不在这里做规范化（那会让日志里出现调用方没写过的路径）。
std::string Vfs::canonicalGuest(const std::string& guest_path) const {
    if (guest_path.empty()) return std::string();
    std::vector<std::string> segs;
    std::string err;
    // clamp_escape：`GetFullPathName` 是**文本**规范化 ⇒ `..` 在根上就停在根，不报错
    splitGuestImpl(*this, guest_path, &segs, &err, /*clamp_escape=*/true);
    std::string out = guestRoot().empty() ? std::string("C:") : guestRoot();
    while (out.size() > 1 && (out.back() == '\\' || out.back() == '/')) out.pop_back();
    if (out.size() == 2 && out[1] == ':') out += '\\';  // "C:" → "C:\"（根目录形态）
    for (const std::string& s : segs) {
        if (out.back() != '\\') out += '\\';
        out += s;
    }
    return out;
}

std::string Vfs::parentGuest(const std::string& guest_path) {
    std::string s = guest_path;
    while (s.size() > 1 && (s.back() == '\\' || s.back() == '/')) s.pop_back();
    const std::size_t pos = s.find_last_of("\\/");
    if (pos == std::string::npos) return std::string();
    if (pos == 0) return std::string();                  // "\\foo" ⇒ 没有父目录可回
    if (hasDrive(s) && pos == 2) return s.substr(0, 3);  // "E:\\foo" ⇒ "E:\\"
    return s.substr(0, pos);
}

std::string Vfs::baseName(const std::string& guest_path) {
    std::string s = guest_path;
    while (s.size() > 1 && (s.back() == '\\' || s.back() == '/')) s.pop_back();
    const std::size_t pos = s.find_last_of("\\/");
    return pos == std::string::npos ? s : s.substr(pos + 1);
}

// =======================================================================================
// ★ P4：`imagehlp!MakeSureDirectoryPathExists`（递归建目录）
//
// 语义（Win32 的文档口径，`.` 见 imagehlp.cpp 文件头）：
//   · "creates all the directories in the specified DirPath, beginning with the root"；
//     每个分隔符（`\` 或 `/`）**之前**的那一段都是目录；**末尾分隔符**把最后一段也标成目录；
//     没有末尾分隔符 ⇒ 最后一段是**文件名**，⛔ 不建它（文档明说：最后一段是目录时必须以分隔符结尾）。
//   · **已存在算成功**（与 CreateDirectoryA 的"已存在即失败"相反）—— 这是真机语义。
//   · 只经本类落盘 ⇒ guest 看到的仍是 Windows 形状，宿主路径不泄漏。
//   · ★ 2026-11-05 写覆盖层：有 `--appdata` 时这些目录建在**影子** `<--appdata>/Game/…` 里
//     （引擎启动路径上就是这么准备 `Eushully\天結…\` 的），⛔ 安装树里一个目录都不建；
//     没有 `--appdata` 时保持旧行为（安装树），由调用方（imagehlp.cpp）打警告。
//
// ★ 为什么前缀要过"是不是根"这一关：`E:\Games\Eushully\天結\save\` 的前缀依次是
//   `E:` / `E:\Games` / `E:\Games\Eushully` / … / `…\天結` / `…\天結\save`。前几个**在 guest 世界里
//   本来就存在**（它们是 guest 根的一段），而 `resolve` 只能看到"guest 根之下的段"⇒ 前缀
//   `E:\Games` 会被解析成 `game_dir/Games`。不拦的话第一次启动就会在安装树旁边造出一棵
//   `Games/Eushully/天結` 假树（实测过：`--game-dir` 是唯一根，那棵树**不在**任何真机上存在）。
//   ⇒ 凡是"等于根 / 是根的祖先"的前缀一律跳过（根不创建）。
// =======================================================================================
bool Vfs::makeSureDirectoryPathExists(const std::string& guest_path, std::string* error) const {
    if (error) error->clear();
    if (!ready()) {
        if (error) *error = "[ready] game_dir 未设置（--game-dir 是唯一根）";
        return false;
    }
    if (guest_path.empty()) {
        if (error) *error = "[invalid] 空路径";
        return false;
    }

    // ★ `--appdata` 的映射脚手架（`<appdata>/Roaming` / `Local` / `Documents`）是**宿主侧**的形态
    //   （plan D5：形态由实现固定）。`resolve()` 只解析、不建目录，而它要求脚手架已存在 ⇒
    //   这里先把那条映射目录建出来（否则"首次用一个新的 --appdata 就写不进 AppData"）。
    const std::string special_text = normalizeSeps(guest_path);
    for (const SpecialRoot& sr : specialRoots()) {
        if (!prefixIsDir(special_text, sr.guest)) continue;
        if (app_data_dir_.empty()) {
            if (error) {
                *error = std::string("[appdata] 特殊目录 \"") + sr.guest + "\" 需要 --appdata，但当前为空";
            }
            return false;
        }
        const fs::path scaffold = (pathFromUtf8(app_data_dir_) / pathFromUtf8(sr.sub)).lexically_normal();
        std::error_code sec;
        if (!fs::is_directory(scaffold, sec)) {
            sec.clear();
            if (!fs::create_directories(scaffold, sec) || sec) {
                if (error) {
                    *error = "AppData 映射目录建不出来：" + (sec ? sec.message() : std::string("宿主拒绝"));
                }
                return false;
            }
            // ★ C6 失效点：AppData 映射脚手架**真的**建出来了（不经过影子解析）。
            invalidatePathCache();
        }
        break;
    }

    // 比较用的规范形：`\` → `/`、去盘符、去前导 / 尾部分隔符（"E:\Games" ⇒ "Games"）。
    auto canon = [](std::string s) {
        s = normalizeSeps(std::move(s));
        if (hasDrive(s)) s.erase(0, 2);
        trimLeadingSeps(s);
        return trimTrailingSeps(std::move(s));
    };
    // "根"的集合：guest 根 + --appdata 的三个特殊目录（它们都**已经存在**）。
    std::vector<std::string> roots;
    roots.push_back(canon(guestRoot()));
    for (const SpecialRoot& sr : specialRoots()) roots.push_back(canon(sr.guest));

    auto atOrAboveRoot = [&](const std::string& raw) {
        const std::string p = canon(raw);
        if (p.empty()) return true;  // 只有盘符 / 只有分隔符 ⇒ 根
        for (const std::string& r : roots) {
            if (r.empty()) continue;
            if (asciiEqualNoCase(r, p)) return true;
            if (r.size() > p.size() && r.compare(0, p.size(), p) == 0 && r[p.size()] == '/') return true;
        }
        return false;
    };

    // 盘符不是目录（`C:` 由 splitGuest 统一剥掉）
    const std::size_t start = hasDrive(guest_path) ? 2u : 0u;
    for (std::size_t i = start; i < guest_path.size(); ++i) {
        const char c = guest_path[i];
        if (c != '\\' && c != '/') continue;
        const std::string dir = guest_path.substr(0, i);
        if (atOrAboveRoot(dir)) continue;  // 根（或根的祖先）不创建
        std::string host;
        std::string why;
        // ★ 建目录是**写**：有 `--appdata` 时落到影子 `<--appdata>/Game/…`（父目录按需创建），
        //   ⛔ 不在安装树里造目录；没有 `--appdata` 时 resolve(Write) 与旧行为相同（安装树）。
        if (!resolve(dir, &host, &why, /*must_exist=*/false, /*resolve_case=*/true,
                     VfsAccess::Write)) {
            if (error) *error = "段 \"" + dir + "\" 解析失败：" + why;
            return false;
        }
        const fs::path hp = pathFromUtf8(host);
        std::error_code ec;
        if (fs::is_directory(hp, ec) && !ec) continue;  // ★ 已存在算成功
        ec.clear();
        // ★ 用 create_directories（不是 create_directory）：宿主侧的**映射脚手架**不属于 guest 路径
        //   —— `--appdata` 下的 `Roaming` / `Local` / `Documents` 是本模拟器的落点形态（plan D5），
        //   guest 只写 `C:\Users\Amayui\AppData\Roaming\…`，那条路径里根本没有 `Roaming` 这一段。
        //   ⇒ 首次写 AppData 时必须能把脚手架一起建出来，否则引擎第一次存档 / 写配置就失败。
        if (!fs::create_directories(hp, ec) || ec) {
            if (error) {
                *error = "建目录 \"" + dir + "\" 失败：" +
                         (ec ? ec.message() : std::string("宿主拒绝"));
            }
            return false;
        }
        // ★ C6 失效点：目录**真的**建出来了（上一行只在"不存在"时才走到这里）。
        invalidatePathCache();
    }
    return true;
}

// =======================================================================================
// ★ C7：只读安装树**内容缓存**（口径见 vfs.h 的 C7 段；这里是唯一实现）
//
//   ★ 为什么这一层值得存在（读数见 `.tmp/vfs-cache/report.md`）：
//     SAVE11 的 `CreateFileA` 在 LIFT_VFS_TIMING 下是 **~440 µs/次成功打开**，其中
//     **宿主 open（`_wfopen_s` → CreateFileW）单独 ~200 µs**、`resolve` 再 ~110 µs/次 ——
//     同一份只读内容被反复打开，付的是 AV / 文件系统的固定成本。缓存命中把这两段一起省掉。
//
//   ★ 失效口径：**每次命中用一次 `hostFileInfo`（size + write time）校验**，不一致就丢弃条目。
//     安装树运行期不变是既有显式假设（vfs.h 的 `invalidatePathCache` 上方），但这条校验是
//     "假设破了也不会静默返回旧字节"的唯一兜底 —— ⛔ 不要为了省 2–5 µs 把它删掉。
//
//   ★ 内容所有权：条目里存 `shared_ptr<const void>`（cookie）。句柄拿到的是它的一个引用 ⇒
//     **逐出只从表里摘掉，不会把别人正在读的内存 `unmap`/`free` 掉**（那是 use-after-free）。
//     cookie 的实际类型只有两种：`vector<uint8_t>`（小文件）与 `MappedFile`（大文件，析构即解除映射）。
// =======================================================================================
namespace {

// 大文件：只读映射（小文件不走这里）。
struct MappedFile {
    void* view = nullptr;
    std::uint64_t size = 0;
#if defined(_WIN32)
    void* mapping = nullptr;  // HANDLE（映射对象本身）
#else
#endif
    MappedFile() = default;
    MappedFile(const MappedFile&) = delete;
    MappedFile& operator=(const MappedFile&) = delete;
    ~MappedFile() {
#if defined(_WIN32)
        if (view != nullptr) ::UnmapViewOfFile(view);
        if (mapping != nullptr) ::CloseHandle(static_cast<HANDLE>(mapping));
#else
        if (view != nullptr && view != MAP_FAILED) ::munmap(view, static_cast<std::size_t>(size));
#endif
    }
};

// 从**已经打开的**只读 `FILE*` 建只读映射（不复制内容 ⇒ 不占常驻内存）。
// ⛔ 不重新 `open`：那正是缓存要省掉的那笔系统调用。
std::shared_ptr<MappedFile> mapReadOnly(std::FILE* fp, std::uint64_t size) {
    if (fp == nullptr || size == 0) return nullptr;
    auto m = std::make_shared<MappedFile>();
    m->size = size;
#if defined(_WIN32)
    const intptr_t os = ::_get_osfhandle(::_fileno(fp));
    if (os == -1) return nullptr;
    const HANDLE file = reinterpret_cast<HANDLE>(os);
    const HANDLE map = ::CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
    if (map == nullptr) return nullptr;
    void* view = ::MapViewOfFile(map, FILE_MAP_READ, 0, 0, 0);
    if (view == nullptr) {
        ::CloseHandle(map);
        return nullptr;
    }
    m->mapping = map;
    m->view = view;
#else
    const int fd = ::fileno(fp);
    if (fd < 0) return nullptr;
    void* view = ::mmap(nullptr, static_cast<std::size_t>(size), PROT_READ, MAP_PRIVATE, fd, 0);
    if (view == MAP_FAILED) return nullptr;
    m->view = view;
#endif
    return m;
}

// 64 位 tell / seek（`std::ftell` 的 long 在 Windows 上是 32 位）。
std::int64_t cacheTell(std::FILE* fp) {
#if defined(_WIN32)
    return ::_ftelli64(fp);
#else
    return static_cast<std::int64_t>(::ftello(fp));
#endif
}

bool cacheSeek(std::FILE* fp, std::int64_t off) {
#if defined(_WIN32)
    return ::_fseeki64(fp, off, SEEK_SET) == 0;
#else
    return ::fseeko(fp, static_cast<off_t>(off), SEEK_SET) == 0;
#endif
}

}  // namespace

void Vfs::dropReadCacheEntry(ReadCacheMap::iterator it) const {
    // 调用方持 `cache_mu_`。
    read_cache_stats_.bytes -= it->second.heap_bytes;
    read_cache_stats_.mapped_bytes -= it->second.map_bytes;
    read_cache_lru_.erase(it->second.lru_pos);
    read_cache_.erase(it);
    ++read_cache_stats_.evictions;
    read_cache_stats_.entries = read_cache_.size();
}

bool Vfs::readCacheLookup(const std::string& host_path, std::shared_ptr<const void>* cookie,
                          ReadCacheEntryView* out) const {
    if (cookie) cookie->reset();
    if (out) *out = ReadCacheEntryView{};
    if (!readCacheEnabled() || host_path.empty()) return false;

    // ★ 校验 stat 在**锁外**做（一次 syscall，别让别的线程等锁）。
    std::uint64_t size = 0;
    std::uint64_t mtime = 0;
    const bool stat_ok = hostFileInfo(host_path, &size, &mtime);

    std::lock_guard<std::mutex> lock(cache_mu_);
    auto it = read_cache_.find(host_path);
    if (it == read_cache_.end()) {
        ++read_cache_stats_.misses;
        return false;
    }
    if (!stat_ok || it->second.size != size || it->second.mtime != mtime) {
        // 内容可能变了（安装树"运行期不变"的假设破了 / 条目已被替换）⇒ 丢弃，按未命中处理。
        ++read_cache_stats_.stale;
        ++read_cache_stats_.misses;
        dropReadCacheEntry(it);
        return false;
    }
    // 命中：搬到 LRU 表尾（最近使用）。
    read_cache_lru_.splice(read_cache_lru_.end(), read_cache_lru_, it->second.lru_pos);
    ++read_cache_stats_.hits;
    if (cookie) *cookie = it->second.cookie;
    if (out) *out = ReadCacheEntryView{it->second.size, it->second.data};
    return true;
}

bool Vfs::readCacheStore(const std::string& host_path, std::FILE* fp,
                         std::shared_ptr<const void>* cookie, ReadCacheEntryView* out) const {
    if (cookie) cookie->reset();
    if (out) *out = ReadCacheEntryView{};
    if (!readCacheEnabled() || fp == nullptr || host_path.empty()) return false;

    std::uint64_t size = 0;
    std::uint64_t mtime = 0;
    if (!hostFileInfo(host_path, &size, &mtime)) return false;

    std::shared_ptr<const void> blob;
    const std::uint8_t* data = nullptr;
    std::uint64_t heap_bytes = 0;
    std::uint64_t map_bytes = 0;
    if (size <= kReadCacheSmallMax) {
        // 小文件：整块进堆（≤ 1 MiB ⇒ 复制一次的代价远小于一次 open）。位置要恢复。
        const std::int64_t pos = cacheTell(fp);
        std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
        std::size_t got = 0;
        if (size != 0) {
            if (!cacheSeek(fp, 0)) return false;
            got = std::fread(bytes.data(), 1, bytes.size(), fp);
        }
        if (pos >= 0) (void)cacheSeek(fp, pos);
        if (got != bytes.size()) return false;
        auto owned = std::make_shared<std::vector<std::uint8_t>>(std::move(bytes));
        data = owned->data();
        heap_bytes = size;
        blob = std::move(owned);
    } else {
        // 大文件：只读 mmap（不读内容、不占堆；页由 OS 页缓存管）。
        auto mapped = mapReadOnly(fp, size);
        if (!mapped) return false;
        data = static_cast<const std::uint8_t*>(mapped->view);
        map_bytes = size;
        blob = std::move(mapped);
    }

    {
        std::lock_guard<std::mutex> lock(cache_mu_);
        // 同路径已存在 ⇒ 先摘掉（旧 cookie 若还被句柄持有，内容仍然有效）。
        auto it = read_cache_.find(host_path);
        if (it != read_cache_.end()) dropReadCacheEntry(it);
        // 条目数上限（mmap 条目不吃字节预算，但每个都吃地址空间）。
        while (read_cache_.size() >= kMaxReadCacheEntries && !read_cache_lru_.empty()) {
            auto victim = read_cache_.find(read_cache_lru_.front());
            if (victim != read_cache_.end()) {
                dropReadCacheEntry(victim);
            } else {
                read_cache_lru_.pop_front();  // 表与 LRU 不一致时自愈（不该发生）
            }
        }
        ReadCacheEntry e;
        e.cookie = blob;
        e.data = data;
        e.size = size;
        e.mtime = mtime;
        e.heap_bytes = heap_bytes;
        e.map_bytes = map_bytes;
        read_cache_lru_.push_back(host_path);
        e.lru_pos = std::prev(read_cache_lru_.end());
        read_cache_.emplace(host_path, std::move(e));
        read_cache_stats_.bytes += heap_bytes;
        read_cache_stats_.mapped_bytes += map_bytes;
        ++read_cache_stats_.stores;
        read_cache_stats_.entries = read_cache_.size();
        // 字节预算：从 LRU 表头（最久未用）逐出堆条目。⚠ 只逐出**堆**条目：
        //   mmap 条目不占预算（任务口径），但也不许把"唯一能逐出的东西"饿死 ——
        //   如果表头全是 mmap，就继续往后找第一个堆条目。
        const std::uint64_t budget = read_cache_budget_mb_ << 20;
        while (read_cache_stats_.bytes > budget) {
            bool dropped = false;
            for (auto lit = read_cache_lru_.begin(); lit != read_cache_lru_.end(); ++lit) {
                auto victim = read_cache_.find(*lit);
                if (victim == read_cache_.end()) {
                    read_cache_lru_.erase(lit);
                    dropped = true;
                    break;
                }
                if (victim->second.heap_bytes == 0) continue;  // mmap：不吃预算，跳过
                dropReadCacheEntry(victim);
                dropped = true;
                break;
            }
            if (!dropped) break;  // 表里已经没有堆条目了（只剩 mmap）⇒ 预算无法再降
        }
    }
    if (cookie) *cookie = blob;
    if (out) *out = ReadCacheEntryView{size, data};
    return true;
}

Vfs::ReadCacheStats Vfs::readCacheStats() const {
    std::lock_guard<std::mutex> lock(cache_mu_);
    ReadCacheStats s = read_cache_stats_;
    s.entries = read_cache_.size();
    return s;
}

void Vfs::clearReadCache() {
    std::lock_guard<std::mutex> lock(cache_mu_);
    read_cache_.clear();
    read_cache_lru_.clear();
    read_cache_stats_ = ReadCacheStats{};
}

}  // namespace lift