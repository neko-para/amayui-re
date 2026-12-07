// emulator-lift · kernel32 文件与路径族（S6：plan §6 S6 / §9 R2）
//
// ★ 这一族的口径：
//   · **路径一律先过 `cpu.vfs`**（唯一根 = `--game-dir`）：A 版入参是 **CP932 字节**（本作的码页），
//     W 版是 UTF-16 ⇒ 两者都先转成 **UTF-8** 再交给 `Vfs::resolve` / `Vfs::find`。
//     相对路径相对 `cpu.vfs->guestCwd()`（解析本身在 vfs.cpp 里做，见那里的 tag 说明）。
//   · **失败必须是 Windows 的真实失败值**：`INVALID_HANDLE_VALUE(0xFFFFFFFF)` / `FALSE` +
//     `cpu.shim.last_error`。vfs 的错误串带 tag（`[notfound]` 等）⇒ 本文件用
//     `vfsErrorToWin32()` 一张表映射；⛔ 不许"看起来成功"。
//   · **句柄值只来自 `HandleTable`**（确定性，0x100 起 4 字节步进）。`HandleKind::File` 的 payload
//     是 `FileState`（持有 `std::FILE*`），`HandleKind::Find` 的是 `FindState`（向量 + 游标）；
//     两者都装 `HandleEntry::destroy`，由 sync 族的 `CloseHandle` 或本族的 `FindClose` 回收。
//   · **`ReadFile` / `WriteFile` 走 `std::fread` / `std::fwrite`**；每次传输前做一次
//     `fseek(0, SEEK_CUR)`（C 标准要求"输出→输入"之间有一个定位函数，否则是未定义行为）。
//   · **枚举顺序 = `Vfs::find` 排序后的顺序**（plan §8.3-4 的确定性要求），⛔ 不用宿主目录顺序。
//   · **时间**：`GetFileTime` / `WIN32_FIND_DATAA` 的三个时间都是**宿主真值**（vfs 的
//     `hostFileTimes` 走 SDL3 `SDL_GetPathInfo`，含创建 / 访问时间）；只有 SDL 失败时才退回
//     `last_write_time` + "此刻两钟差值"的近似（三值相同、同一次运行内单调）。
//   · **日志**：每一次"成功但不真做"（卷信息 / 时间近似 / 不建模的 FILE_FLAG_*）留一行 `shimLog`；
//     参数非法 / 未提交缓冲区 / 无效句柄 ⇒ `shimAbort` / `HandleTable::invalidHandle`（响亮失败）。
//
// ⚠ 偏差（逐条；M1 的边界，按 plan §9 R2 "先只实现游戏实际用到的形态"）：
//   1. **`SetFilePointerEx` 的 `argc` 是 5 不是 4**：x86 stdcall 下 `LARGE_INTEGER`（8 字节）
//      占两个栈槽 ⇒ 真机导出是 `SetFilePointerEx@20`（hFile / lo / hi / lpNew / method）。
//      写 4 会让**每次调用漏弹 4 字节栈**（几百次后炸在别处）。同样地，
//      `GetFileTime`/`SetFileTime` 的 4 个参数都是指针 ⇒ argc=4 没问题。
//   2. **`dwShareMode` 按"每一对同路径句柄双向"判定**：新请求的 access 位撞已有句柄的 share、
//      已有句柄的 access 位撞新请求的 share ⇒ `ERROR_SHARING_VIOLATION(32)`；冲突**只由访问位
//      定义**，`access = 0` 的打开（只查属性的探针）不请求任何访问位 ⇒ 两个方向都不参与冲突。
//      ⛔ 仍**不实现真共享锁**，也**不建模** `FILE_SHARE_DELETE` 与 `DELETE` 访问位
//      （`0x00010000`；本模拟器只有一个进程、没有别的进程能删/锁文件）—— 请求了 DELETE 会留日志。
//   3. **`dwFlagsAndAttributes` 基本忽略**：`FILE_FLAG_BACKUP_SEMANTICS`（开目录）/
//      `FILE_FLAG_DELETE_ON_CLOSE` / `FILE_ATTRIBUTE_TEMPORARY` / `FILE_FLAG_OVERLAPPED` **都不建模**
//      （不实现删除 / 临时 / 重叠 I/O 语义）；四个位**各自在打开点留一行记录**
//      （`BACKUP_SEMANTICS` / `TEMPORARY` / `OVERLAPPED` = Debug，`DELETE_ON_CLOSE` = Info，
//      见 `createFile`）。**目录仍然打不开**（真机不带这个标志也打不开）。
//   4. **`lpSecurityAttributes` / `hTemplateFile` 忽略**：本模拟器没有安全描述符与文件模板。
//   5. **`SetFileAttributesA` 只模拟 READONLY**（宿主权限位）；HIDDEN / SYSTEM / ARCHIVE 等属性位
//      只回读成"文件恒有 ARCHIVE"，⛔ 不落盘。请求了别的位会留一行日志。
//   6. **`GetVolumeInformationA` 是固定值**：卷名 `"AGE"`、序列号常量、文件系统 `"NTFS"`、
//      `FILE_CASE_PRESERVED_NAMES | FILE_UNICODE_ON_DISK`（**不**报 CASE_SENSITIVE —— 我们的 VFS
//      确实是大小写不敏感的）。每次调用留一行日志。
//   7. **`CopyFileA` 用宿主 `copy_file`**：跨卷复制由宿主负责（Windows 的 `CopyFile` 也是）；
//      文件属性 / 时间戳的复制不在本模拟器保证范围内。
//   8. **`GetTempPathA` / `GetTempFileNameA` 的落点 = `<--appdata>/Local/Temp`**（guest 文本
//      `C:\Users\Amayui\AppData\Local\Temp`，与 `TEMP` / `TMP` / 环境块**同源**；2026-11-05 改）。
//      没有 `--appdata` ⇒ 二者都**响亮失败**（⛔ 不再退回 `--game-dir/.lift-tmp`：那是对安装树的写）。
//      `GetTempFileNameA` 的 `uUnique != 0` 按文档**用调用方的值**（只看低 16 位、`%04X` 大写）、
//      **不创建文件**、返回 `uUnique` 本身；`uUnique == 0` 时**有意偏差**：从 0 起找第一个空号
//      （真机从系统时间起，这里确定性优先）并创建那个空文件。前缀一律按字节截到 **3** 个字符，
//      扩展名 `.TMP`（文档形态，大写）。
//   9. **`FindFirstFileA` 的 `cAlternateFileName`（8.3 短名）恒为 0**（plan §9 R2 点名不做）。
//      `WIN32_FIND_DATAA` / `GetFileTime` 的三个时间是**宿主真值**（vfs 的 `hostFileTimes`：
//      Windows 走 SDL3 `SDL_GetPathInfo`；macOS 走 `stat` 的 `st_birthtimespec`（SDL 在 POSIX 给的是
//      ctime）；其它 POSIX 接受 ctime 回退）；只有取时间失败时才三值一起退回 mtime 近似。
//  10. **`SetFileTime` 真写宿主时间戳**（Windows 走 `CreateFileW(FILE_WRITE_ATTRIBUTES)` +
//      `::SetFileTime`，三个时间都能写；macOS 走 `utimensat`（access/write）+
//      `setattrlist(ATTR_CMN_CRTIME)`（creation）；其它 POSIX 走 `utimensat`，creation 写不了 ⇒
//      留一行日志（文档也明说"not all file systems can record creation and last access times"）。
//      `lpXxxTime` 为 NULL 或两个 DWORD 全 0 ⇒ 不改那一个；
//      两个 DWORD 全 0xFFFFFFFF（文档的"禁止后续更新"哨兵）⇒ 只记日志、不改（宿主时间戳没有这个
//      开关）。⛔ 不再"返回成功但什么都不做"。
//  11. **`GetCurrentDirectoryW` 是 W 版里唯一多做的一条**（`GetCurrentDirectoryA/W` 同一份实现），
//      其余 W 版只做任务点名的 `CreateFileW`。
//  12. **写覆盖层（2026-11-05，`REQ-01M6KNBE5FP87DAC93ZRQ1K1DK`）：`--game-dir` 只读。**
//      有 `--appdata` 时，"落点本来在 `--game-dir`"的写改到 `<--appdata>/Game/…`（影子目录，
//      见 `runtime/vfs.h` 文件上方）；写打开已有文件先 **copy-up**（读改写不丢内容）；读先影子、
//      再安装树。**没有 `--appdata` 时保持旧行为**（写仍落 `--game-dir`），但每次写都打一行
//      `⚠` 警告 —— ⛔ 不静默写安装树。⚠ **没有 whiteout**：`DeleteFileA` / `MoveFileA` /
//      `RemoveDirectoryA` / `SetFileAttributesA` 对"只在安装树里"的路径**响亮失败**（`5`），
//      ⛔ 绝不改安装树；引擎自己写出来的东西在影子里，照常可删 / 可改。
//      ⚠ `createFile` 的"会新建"分支**按需建影子父目录**（engine 的形态见 vfs.h）：父目录在
//      guest 世界里不存在也可能成功 —— 这是覆盖层的有意偏差，`CreateDirectoryA` 仍要求父目录存在。
#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#if !defined(_WIN32)
#include <sys/types.h>
#include <unistd.h>  // fseeko / ftello / off_t（Windows 上走 _fseeki64 / _ftelli64）
#endif

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>  // SetFileTime 的宿主侧实现（CreateFileW + ::SetFileTime）
#else
#include <fcntl.h>      // AT_FDCWD
#include <sys/stat.h>   // utimensat / timespec
#if defined(__APPLE__)
#include <sys/attr.h>   // setattrlist / ATTR_CMN_CRTIME（macOS 的 birthtime 写入口）
#endif
#endif

#include "core/cp932.h"
#include "win32-obj/input.h"
#include "core/vfs.h"   // HostDirEntry / kAttr* / Vfs 的完整定义（x86.h 只前置声明 Vfs）
#include "core/x86.h"
#include "win32-shim/kernel32_file.h"
#include "win32-shim/register.h"

namespace lift {
namespace {

namespace fs = std::filesystem;

// ---------------------------------------------------------------------------------------
// 错误码（只列本族用到的；数值与 Win32 一致）
// ---------------------------------------------------------------------------------------
constexpr std::uint32_t kErrFileNotFound = 2u;
constexpr std::uint32_t kErrPathNotFound = 3u;
constexpr std::uint32_t kErrAccessDenied = 5u;
constexpr std::uint32_t kErrInvalidHandle = 6u;
constexpr std::uint32_t kErrNoMoreFiles = 18u;
constexpr std::uint32_t kErrWriteFault = 29u;
constexpr std::uint32_t kErrReadFault = 30u;
constexpr std::uint32_t kErrSharingViolation = 32u;
constexpr std::uint32_t kErrFileExists = 80u;
constexpr std::uint32_t kErrInvalidParameter = 87u;
constexpr std::uint32_t kErrCallNotImplemented = 120u;
constexpr std::uint32_t kErrInsufficientBuffer = 122u;
constexpr std::uint32_t kErrInvalidName = 123u;
constexpr std::uint32_t kErrNegativeSeek = 131u;
constexpr std::uint32_t kErrDirNotEmpty = 145u;
constexpr std::uint32_t kErrAlreadyExists = 183u;
constexpr std::uint32_t kErrDirectory = 267u;

// 返回值
constexpr std::uint32_t kInvalidHandleValue = 0xFFFFFFFFu;
constexpr std::uint32_t kInvalidSetFilePointer = 0xFFFFFFFFu;

// =======================================================================================
// ★ 临时诊断层（`LIFT_SAVE_TRACE=1`；默认零输出）—— 只为「读档列表每槽摘要」这一单取证。
//
//   口径：
//   · **默认零输出**（env 未设 ⇒ 一次 fputs 都不发生，不改任何行为）；
//   · 只打 SAVE*.DAT / RT.DAT / RT.BAK 这类**存档文件**的每一次打开 / 读 / 写 / 定位；
//   · 每条都带 **offset（读之前）/ len / 返回后的游标 / 前 32 字节 hex**；
//   · ⛔ 不改返回值、不改游标、不改权限判定。取证结束后整段可删（调用点各 1 个 `if`）。
// =======================================================================================
bool saveTraceEnabled() {
    static const bool on = std::getenv("LIFT_SAVE_TRACE") != nullptr;
    return on;
}

void saveTrace(const char* fmt, ...) {
    if (!saveTraceEnabled()) return;
    std::fputs("[save-trace] ", stderr);
    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(stderr, fmt, ap);
    va_end(ap);
    std::fputc('\n', stderr);
    std::fflush(stderr);
}

// 只看文件名的 basename（guest 路径是 UTF-8；存档名是 ASCII）；大小写不敏感。
bool isSaveTracePath(const std::string& guest_path) {
    const std::size_t slash = guest_path.find_last_of("\\/");
    std::string base = slash == std::string::npos ? guest_path : guest_path.substr(slash + 1);
    for (char& c : base) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    if (base == "RT.DAT" || base == "RT.BAK") return true;
    if (base.rfind("SAVE", 0) != 0) return false;
    return base.size() >= 4 && base.compare(base.size() - 4, 4, ".DAT") == 0;
}

// 前 n 字节 hex（只诊断用）。
std::string hexHead(const std::uint8_t* p, std::size_t n) {
    static const char* kDigits = "0123456789abcdef";
    const std::size_t k = n < 32 ? n : 32;
    std::string s;
    s.reserve(k * 3);
    for (std::size_t i = 0; i < k; ++i) {
        if (i) s.push_back(' ');
        s.push_back(kDigits[p[i] >> 4]);
        s.push_back(kDigits[p[i] & 0x0F]);
    }
    return s;
}

// 访问位 / disposition / seek method（Win32 常量）
constexpr std::uint32_t kGenericRead = 0x80000000u;
constexpr std::uint32_t kGenericWrite = 0x40000000u;
constexpr std::uint32_t kGenericAll = 0x10000000u;
constexpr std::uint32_t kFileReadData = 0x00000001u;
constexpr std::uint32_t kFileWriteData = 0x00000002u;
constexpr std::uint32_t kFileAppendData = 0x00000004u;
constexpr std::uint32_t kFileDelete = 0x00010000u;  // DELETE：不建模（见文件头偏差 2）

// 本族内部的"读 / 写"两位：数值**故意**与 FILE_SHARE_READ / FILE_SHARE_WRITE 对齐，
// 这样共享冲突可以直接按位比（`access & ~share`），不需要再做一次映射。
constexpr std::uint32_t kAccessRead = 0x00000001u;   // FILE_SHARE_READ
constexpr std::uint32_t kAccessWrite = 0x00000002u;  // FILE_SHARE_WRITE
constexpr std::uint32_t kAccessMask = kAccessRead | kAccessWrite;

constexpr std::uint32_t kCreateNew = 1u;
constexpr std::uint32_t kCreateAlways = 2u;
constexpr std::uint32_t kOpenExisting = 3u;
constexpr std::uint32_t kOpenAlways = 4u;
constexpr std::uint32_t kTruncateExisting = 5u;

constexpr std::uint32_t kFileBegin = 0u;
constexpr std::uint32_t kFileCurrent = 1u;
constexpr std::uint32_t kFileEnd = 2u;

constexpr std::uint32_t kFileFlagBackupSemantics = 0x02000000u;
// 偏差 3：以下三位在本线都不建模，只在 `createFile` 打开点各留一行记录。
constexpr std::uint32_t kFileFlagDeleteOnClose = 0x04000000u;   // FILE_FLAG_DELETE_ON_CLOSE
constexpr std::uint32_t kFileAttributeTemporary = 0x00000100u;  // FILE_ATTRIBUTE_TEMPORARY
constexpr std::uint32_t kFileFlagOverlapped = 0x40000000u;      // FILE_FLAG_OVERLAPPED

// WIN32_FIND_DATAA（x86，0x140 字节）的字段偏移
constexpr std::uint32_t kFindDataSize = 0x140u;
constexpr std::uint32_t kFdAttributes = 0x00u;
constexpr std::uint32_t kFdCreationTime = 0x04u;
constexpr std::uint32_t kFdLastAccessTime = 0x0Cu;
constexpr std::uint32_t kFdLastWriteTime = 0x14u;
constexpr std::uint32_t kFdSizeHigh = 0x1Cu;
constexpr std::uint32_t kFdSizeLow = 0x20u;
constexpr std::uint32_t kFdReserved0 = 0x24u;
constexpr std::uint32_t kFdReserved1 = 0x28u;
constexpr std::uint32_t kFdFileName = 0x2Cu;
constexpr std::uint32_t kFdFileNameChars = 260u;
constexpr std::uint32_t kFdAltName = 0x130u;
constexpr std::uint32_t kFdAltNameChars = 14u;

// 1601-01-01 → 1970-01-01 的 100 ns 数（与 kernel32_time.cpp / vfs.cpp 同一个常数）
constexpr std::int64_t kFileTimeEpochDelta = 116444736000000000ll;

// 卷信息的固定值（偏差 6）
constexpr std::uint32_t kFixedVolumeSerial = 0x41474531u;   // "AGE1"
constexpr std::uint32_t kMaxComponentLength = 255u;
constexpr std::uint32_t kFileSystemFlags = 0x00000002u | 0x00000004u;  // CASE_PRESERVED | UNICODE_ON_DISK

// ---------------------------------------------------------------------------------------
// UTF-8 ↔ UTF-16
// ★ 实现在 `runtime/cp932.cpp`（`utf8ToUtf16` / `utf16ToUtf8`）：W 版 API 的多个 shim 都要用，
//   放一处免得每族各写一份（行为与原先的局部版本逐行相同）。
// ---------------------------------------------------------------------------------------

// ---------------------------------------------------------------------------------------
// 宿主路径 / 目录项的小工具
// ---------------------------------------------------------------------------------------
fs::path pathFromUtf8(std::string_view s) {
    const std::u8string u(reinterpret_cast<const char8_t*>(s.data()), s.size());
    return fs::path(u);
}

std::string pathToUtf8(const fs::path& p) {
    const std::u8string u = p.u8string();
    return std::string(reinterpret_cast<const char*>(u.data()), u.size());
}

// ★ 为什么不是 `std::fopen`：MSVC 的窄字符 `fopen` 按 **ANSI 代码页**解释路径，而本仓的路径
//   一律 UTF-8（游戏目录本身是日文名）⇒ Windows 上必须走宽字符版（`_wfopen_s`，避免 C4996）。
std::FILE* openHostFile(const std::string& host_utf8, const char* mode) {
#if defined(_WIN32)
    const std::wstring wp = pathFromUtf8(host_utf8).wstring();
    const std::wstring wm(mode, mode + std::strlen(mode));
    std::FILE* fp = nullptr;
    if (::_wfopen_s(&fp, wp.c_str(), wm.c_str()) != 0) return nullptr;
    return fp;
#else
    return std::fopen(host_utf8.c_str(), mode);
#endif
}

// errno 的可读文本（`strerror` 在 MSVC 上已弃用 ⇒ 走 `strerror_s`）
std::string errnoText(int e) {
#if defined(_WIN32)
    char buf[160] = {};
    ::strerror_s(buf, sizeof(buf), e);
    return std::string(buf);
#else
    return std::string(std::strerror(e));
#endif
}

// 64 位 seek（std::fseek 的 long 在 Windows 上是 32 位 ⇒ 超过 2 GiB 会失效）
int seekFile64(std::FILE* fp, std::int64_t offset, int whence) {
#if defined(_WIN32)
    return ::_fseeki64(fp, offset, whence);
#else
    return ::fseeko(fp, static_cast<off_t>(offset), whence);
#endif
}

std::int64_t tellFile64(std::FILE* fp) {
#if defined(_WIN32)
    return ::_ftelli64(fp);
#else
    return static_cast<std::int64_t>(::ftello(fp));
#endif
}

// `file_time_type` → FILETIME 100 ns：**只在 SDL 取不到真值时**兜底（近似口径同 vfs.cpp 的
// fileTime100ns；三值相同、同一次运行内单调），不是默认路径。
std::int64_t fileTime100ns(fs::file_time_type t) {
    using hundred_ns = std::chrono::duration<std::int64_t, std::ratio<1, 10000000>>;
    const auto now_file = fs::file_time_type::clock::now();
    const auto now_sys = std::chrono::system_clock::now();
    const auto delta = t - now_file;
    const auto sys = now_sys + std::chrono::duration_cast<std::chrono::system_clock::duration>(delta);
    return std::chrono::duration_cast<hundred_ns>(sys.time_since_epoch()).count() + kFileTimeEpochDelta;
}

// 宿主上的属性近似（文件恒有 ARCHIVE；只读由宿主权限位推）
std::uint32_t attributesOfStatus(const fs::file_status& st) {
    if (fs::is_directory(st)) return kAttrDirectory;
    std::uint32_t a = kAttrArchive;
    if ((st.permissions() & fs::perms::owner_write) == fs::perms::none) a |= kAttrReadOnly;
    return a;
}

// vfs 的 error tag → Win32 错误码（映射表与 vfs.cpp 文件头的 tag 清单一一对应）
std::uint32_t vfsErrorToWin32(const std::string& e) {
    if (e.rfind("[notfound]", 0) == 0) return kErrFileNotFound;
    if (e.rfind("[notdir]", 0) == 0) return kErrPathNotFound;
    if (e.rfind("[escape]", 0) == 0) return kErrAccessDenied;
    if (e.rfind("[ambiguous]", 0) == 0) return kErrInvalidName;
    if (e.rfind("[invalid]", 0) == 0) return kErrInvalidName;
    if (e.rfind("[io]", 0) == 0) return kErrAccessDenied;
    return kErrPathNotFound;
}

std::uint32_t errnoToWin32(int e) {
    switch (e) {
        case ENOENT: return kErrFileNotFound;
        case EACCES:
        case EPERM: return kErrAccessDenied;
        case EEXIST: return kErrFileExists;
        case ENOSPC: return 39u;  // ERROR_HANDLE_DISK_FULL
        default: return kErrAccessDenied;
    }
}

// =======================================================================================
// ★ 诊断：`CreateFileA` 热路径的**分段计时**（`LIFT_VFS_TIMING=1`；缺省档零开销）
//
//   为什么要这一段：`CreateFileA` 在 SAVE11 里是 184 µs/次（点击帧 20.4 ms / 111 次），
//   而"贵在哪"只能从**段**上看：resolve（逐段 stat + 可能的整目录枚举）、exists/is_directory、
//   shareViolation、句柄表插入、**真正的 CreateFileW**（AV/文件系统固定成本）、首次 ReadFile。
//
//   口径：
//   · **默认档零开销**：`on()` 是一次静态 bool 判定（与 `saveTraceEnabled()` 同一形态）；
//     关档时不取时、不记账、不打任何字节。
//   · 只累计（ns + 次数 + 分布），**在运行收尾打一次块**（⛔ 不周期性输出 —— AGENTS §12.8）。
//   · **burst 分组**：相邻两次 `CreateFileA` 的间隔 > 100 ms 就切一组 ⇒ 一次装载 / 一次点击
//     各自成组，这样"装载帧 vs 点击窗口"的对比不必依赖帧号（AOT 臂没有帧号可读）。
//     ⚠ 分组阈值是人挑的（100 ms）：它把"同一个装载 / 点击动作"的连续打开归到一组，不参与判据。
//   · ⛔ 不改任何返回值 / 错误码 / 游标；`readFile` 的两段计时只包住宿主读写。
// =======================================================================================
namespace vfstime {

using SteadyClock = std::chrono::steady_clock;

bool on() {
    static const bool v = std::getenv("LIFT_VFS_TIMING") != nullptr;
    return v;
}

std::uint64_t nowNs() {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(SteadyClock::now().time_since_epoch()).count());
}

// 一次打开的段（ns）；`total` = 整次 shim 的墙钟（含没单独列出的部分）。
struct Span {
    std::uint64_t resolve = 0;
    std::uint64_t exists = 0;   // fs::exists + fs::is_directory
    std::uint64_t share = 0;    // shareViolation
    std::uint64_t cache = 0;    // 内容缓存：查找（含校验 stat）/ 未命中后的存入
    std::uint64_t open = 0;     // openHostFile（真正的 CreateFileW）
    std::uint64_t insert = 0;   // new FileState + 句柄表 add
    std::uint64_t total = 0;
};

// 一次打开里**要计数**的事实（与时间分开：时间进 Span，次数进 Facts）。
struct Facts {
    std::uint64_t resolve_ok = 0;    // 解析成功（含负缓存未命中的真解析 / 影子命中）
    std::uint64_t resolve_fail = 0;
    std::uint64_t isdir = 0;
    std::uint64_t share = 0;         // 共享冲突（错误 32）
    std::uint64_t open_ok = 0;       // 真的打开了宿主文件（或走了缓存句柄）
    std::uint64_t open_fail = 0;
    std::uint64_t cache_hit = 0;     // 只读内容缓存命中（跳过 exists/isdir/真 open）
    std::uint64_t cache_miss = 0;    // 够格进缓存但没命中
    std::uint64_t write_intent = 0;  // 写意图（一律不走内容缓存）
    std::uint64_t resolve_ok_ns = 0; // 解析成功那一段的 ns（失败探测的枚举不算进来）
};

struct Totals {
    std::uint64_t calls = 0;
    Span span;
    Facts f;
    std::uint64_t resolve_ok_ns = 0;  // 其中"解析成功"那部分（失败探测的枚举不算进来）
    std::uint64_t read_calls = 0;
    std::uint64_t read_ns = 0;           // 整次 ReadFile
    std::uint64_t read_host_ns = 0;      // 其中宿主 read（fread / memcpy）
    std::uint64_t first_read_calls = 0;  // offset == 0 的读（= 首次触碰内容）
    std::uint64_t first_read_ns = 0;
    std::uint64_t first_read_host_ns = 0;
};

constexpr std::uint64_t kGapNs = 100ull * 1000ull * 1000ull;  // burst 分组阈值（100 ms）
constexpr std::size_t kMaxGroups = 96;

struct Group {
    std::uint64_t frame = 0;  // Present 帧号（与 `--profile-slow-frames` 的 n= 同一个计数）
    std::uint64_t start_ns = 0;
    std::uint64_t end_ns = 0;
    Totals t;
};

struct State {
    Totals all;
    Totals hit;   // 只统计**内容缓存命中**的那些调用（"命中 ns/次"的分子）
    Totals miss;  // 只统计**够格但未命中**的那些调用（真打开 + 存入）
    Group cur;
    bool cur_open = false;
    std::uint64_t frame = 0;  // 已过的帧边界数（= 已 Present 的帧数）
    std::vector<Group> groups;
    Group overflow {};
    std::uint64_t handles_max = 0;
    const Vfs* vfs = nullptr;  // 第一次 `CreateFileA` 记下（只用于收尾打缓存读数）
};

// 收尾打印（`atexit` 一次；⛔ 不是周期性输出）。前置声明：`state()` 在首次调用时注册它。
void printSummary();

State& state() {
    static State s;
    // ★ 打印挂在 `atexit` 上（**不是**静态对象的析构）：`std::exit` 先跑 atexit 处理器、
    //   再销毁静态对象 ⇒ 这样 `s` 在打印时一定还活着（否则 `s.groups` 的 vector 已经被销毁，
    //   读数会只剩最后一组 —— 实测踩过：整跑 1535 次调用，表里只出现 12 次）。
    static const bool registered = [] {
        std::atexit(&printSummary);
        return true;
    }();
    (void)registered;
    return s;
}

void addSpan(Span* dst, const Span& s) {
    dst->resolve += s.resolve;
    dst->exists += s.exists;
    dst->share += s.share;
    dst->cache += s.cache;
    dst->open += s.open;
    dst->insert += s.insert;
    dst->total += s.total;
}

void addFacts(Facts* dst, const Facts& f) {
    dst->resolve_ok += f.resolve_ok;
    dst->resolve_fail += f.resolve_fail;
    dst->isdir += f.isdir;
    dst->share += f.share;
    dst->open_ok += f.open_ok;
    dst->open_fail += f.open_fail;
    dst->cache_hit += f.cache_hit;
    dst->cache_miss += f.cache_miss;
    dst->write_intent += f.write_intent;
    dst->resolve_ok_ns += f.resolve_ok_ns;
}

// 收尾打印（`atexit` 一次；⛔ 不是周期性输出）。
void closeGroup() {
    State& s = state();
    if (!s.cur_open) return;
    s.cur_open = false;
    if (s.cur.t.calls == 0) return;
    if (s.groups.size() < kMaxGroups) {
        s.groups.push_back(s.cur);
    } else {
        s.overflow.end_ns = s.cur.end_ns;
        s.overflow.t.calls += s.cur.t.calls;
        addSpan(&s.overflow.t.span, s.cur.t.span);
        addFacts(&s.overflow.t.f, s.cur.t.f);
        s.overflow.t.read_calls += s.cur.t.read_calls;
        s.overflow.t.read_ns += s.cur.t.read_ns;
        s.overflow.t.read_host_ns += s.cur.t.read_host_ns;
    }
    s.cur = Group{};
}

// 一次 `CreateFileA` 收口。
void commit(std::uint64_t start_ns, const Span& sp, const Facts& f) {
    State& s = state();
    const std::uint64_t end_ns = start_ns + sp.total;
    if (!s.cur_open || start_ns > s.cur.end_ns + kGapNs) {
        closeGroup();
        s.cur = Group{};
        s.cur.start_ns = start_ns;
        s.cur.frame = s.frame + 1;  // 这一帧（帧边界还没到）
        s.cur_open = true;
    }
    s.cur.end_ns = end_ns;
    s.cur.t.calls++;
    addSpan(&s.cur.t.span, sp);
    addFacts(&s.cur.t.f, f);
    s.all.calls++;
    addSpan(&s.all.span, sp);
    addFacts(&s.all.f, f);
    // 命中 / 够格未命中分开记（"命中 ns/次、未命中 ns/次"的唯一来源）
    Totals* which = nullptr;
    if (f.cache_hit != 0) {
        which = &s.hit;
    } else if (f.cache_miss != 0) {
        which = &s.miss;
    }
    if (which != nullptr) {
        which->calls++;
        addSpan(&which->span, sp);
        addFacts(&which->f, f);
    }
}

// 一次打开的分段计时器：构造取时、析构收口（**早退分支也自动收口**）。
struct Probe {
    bool on = false;
    std::uint64_t t0 = 0;
    std::uint64_t t = 0;
    Span sp;
    Facts f;
    const HandleTable* handles = nullptr;

    explicit Probe(const HandleTable* h) : on(vfstime::on()), handles(h) {
        if (on) t0 = t = vfstime::nowNs();
    }
    void mark(std::uint64_t Span::*field) {
        if (!on) return;
        const std::uint64_t now = vfstime::nowNs();
        sp.*field += now - t;
        t = now;
    }
    ~Probe() {
        if (!on) return;
        sp.total = vfstime::nowNs() - t0;
        if (f.resolve_ok != 0) f.resolve_ok_ns = sp.resolve;
        State& s = vfstime::state();
        if (handles != nullptr && handles->size() > s.handles_max) s.handles_max = handles->size();
        vfstime::commit(t0, sp, f);
    }
};

double ms(std::uint64_t ns) { return static_cast<double>(ns) / 1.0e6; }
double us(std::uint64_t ns) { return static_cast<double>(ns) / 1.0e3; }

double pct(std::uint64_t part, std::uint64_t whole) {
    return whole != 0 ? 100.0 * static_cast<double>(part) / static_cast<double>(whole) : 0.0;
}

void printRow(const char* tag, const Totals& t) {
    std::printf(
        "vfs-timing: %-10s calls=%-6llu resolve=%8.3fms exists=%8.3fms share=%8.3fms cache=%8.3fms "
        "insert=%8.3fms openW=%9.3fms total=%9.3fms\n",
        tag, static_cast<unsigned long long>(t.calls), ms(t.span.resolve), ms(t.span.exists),
        ms(t.span.share), ms(t.span.cache), ms(t.span.insert), ms(t.span.open), ms(t.span.total));
}

void printSummary() {
    State& s = state();
    closeGroup();
    if (s.all.calls == 0) return;
    const Totals& t = s.all;
    const VfsDiagCounters dc = vfsDiagCounters();
    std::printf("\n=== vfs-timing（LIFT_VFS_TIMING=1；一次性读数，缺省档不打）===\n");
    std::printf(
        "vfs-timing: CreateFileA/创建调用=%llu 解析成功=%llu 解析失败=%llu（其中负缓存命中=%llu）"
        " 目录=%llu 共享冲突=%llu 真打开成功=%llu 打开失败=%llu 缓存命中=%llu 缓存未命中=%llu "
        "写意图=%llu\n",
        static_cast<unsigned long long>(t.calls), static_cast<unsigned long long>(t.f.resolve_ok),
        static_cast<unsigned long long>(t.f.resolve_fail), static_cast<unsigned long long>(dc.negative_hits),
        static_cast<unsigned long long>(t.f.isdir), static_cast<unsigned long long>(t.f.share),
        static_cast<unsigned long long>(t.f.open_ok), static_cast<unsigned long long>(t.f.open_fail),
        static_cast<unsigned long long>(t.f.cache_hit), static_cast<unsigned long long>(t.f.cache_miss),
        static_cast<unsigned long long>(t.f.write_intent));
    printRow("TOTAL", t);
    if (s.hit.calls != 0) printRow("缓存命中", s.hit);
    if (s.miss.calls != 0) printRow("未命中(够格)", s.miss);
    std::printf(
        "vfs-timing: 占比: resolve=%.1f%% exists+isdir=%.1f%% shareViolation=%.1f%% 内容缓存=%.1f%% "
        "句柄表插入=%.1f%% CreateFileW=%.1f%%（合计 %.3f ms）\n",
        pct(t.span.resolve, t.span.total), pct(t.span.exists, t.span.total),
        pct(t.span.share, t.span.total), pct(t.span.cache, t.span.total), pct(t.span.insert, t.span.total),
        pct(t.span.open, t.span.total), ms(t.span.total));
    const std::uint64_t ok = t.f.open_ok != 0 ? t.f.open_ok : 1;
    std::printf(
        "vfs-timing: 单次均值（按成功打开 %llu 次折算）: resolve=%.2fµs exists+isdir=%.2fµs "
        "share=%.2fµs cache=%.2fµs insert=%.2fµs openW=%.2fµs 合计=%.2fµs/次\n",
        static_cast<unsigned long long>(t.f.open_ok), us(t.span.resolve / ok), us(t.span.exists / ok),
        us(t.span.share / ok), us(t.span.cache / ok), us(t.span.insert / ok), us(t.span.open / ok),
        us(t.span.total / ok));
    // ★ 命中 / 未命中的**单次**成本（判据要的就是这两个数；分母是各自的调用数）
    if (s.hit.calls != 0) {
        std::printf(
            "vfs-timing: 缓存命中 ns/次: 合计=%.2fµs/次（resolve=%.2f exists+isdir=%.2f share=%.2f "
            "cache=%.2f insert=%.2f openW=%.2f；%llu 次）\n",
            us(s.hit.span.total / s.hit.calls), us(s.hit.span.resolve / s.hit.calls),
            us(s.hit.span.exists / s.hit.calls), us(s.hit.span.share / s.hit.calls),
            us(s.hit.span.cache / s.hit.calls), us(s.hit.span.insert / s.hit.calls),
            us(s.hit.span.open / s.hit.calls), static_cast<unsigned long long>(s.hit.calls));
    }
    if (s.miss.calls != 0) {
        std::printf(
            "vfs-timing: 未命中 ns/次: 合计=%.2fµs/次（resolve=%.2f exists+isdir=%.2f share=%.2f "
            "cache=%.2f insert=%.2f openW=%.2f；%llu 次）\n",
            us(s.miss.span.total / s.miss.calls), us(s.miss.span.resolve / s.miss.calls),
            us(s.miss.span.exists / s.miss.calls), us(s.miss.span.share / s.miss.calls),
            us(s.miss.span.cache / s.miss.calls), us(s.miss.span.insert / s.miss.calls),
            us(s.miss.span.open / s.miss.calls), static_cast<unsigned long long>(s.miss.calls));
    }
    // 缓存自身的读数（条目 / 字节 / 校验失效次数；由第一次 `CreateFileA` 记下的 Vfs 指针取）
    if (s.vfs != nullptr) {
        const Vfs::ReadCacheStats cs = s.vfs->readCacheStats();
        std::printf(
            "vfs-cache: 条目=%llu 堆字节=%.2f MiB 映射字节=%.2f MiB 命中=%llu 未命中=%llu "
            "校验失效=%llu 存入=%llu 逐出=%llu 预算=%llu MiB\n",
            static_cast<unsigned long long>(cs.entries),
            static_cast<double>(cs.bytes) / (1024.0 * 1024.0),
            static_cast<double>(cs.mapped_bytes) / (1024.0 * 1024.0),
            static_cast<unsigned long long>(cs.hits), static_cast<unsigned long long>(cs.misses),
            static_cast<unsigned long long>(cs.stale), static_cast<unsigned long long>(cs.stores),
            static_cast<unsigned long long>(cs.evictions),
            static_cast<unsigned long long>(s.vfs->readCacheBudgetMb()));
    }
    // 路径解析两层的读数（C5 目录索引 / C8 正解析缓存；**不计入 `vfs-timing` 的耗时列**）：
    //   · `建表` = 整目录枚举次数 —— 本轮的目标就是把它从 388 压到 ≤5（见单里的判据）；
    //   · `走索引的段查询` 与 `目录枚举` 一起看才能判"索引真的在替 stat + 枚举"；
    //   · `正缓存命中` 与 `存入` 判"正表真的在用"（⛔ 只读读数，不参与任何判定）。
    if (s.vfs != nullptr) {
        const Vfs::PathResolveStats ps = s.vfs->pathResolveStats();
        std::printf(
            "vfs-paths: 目录索引 建表=%llu 次 走索引的段查询=%llu 次（dir-index=%s）；"
            "正解析缓存 命中=%llu 存入=%llu（resolve-cache=%s）\n",
            static_cast<unsigned long long>(ps.dir_index_builds),
            static_cast<unsigned long long>(ps.dir_index_lookups),
            s.vfs->dirIndexEnabled() ? "on" : "off",
            static_cast<unsigned long long>(ps.positive_hits),
            static_cast<unsigned long long>(ps.positive_stores),
            s.vfs->positiveCacheEnabled() ? "on" : "off");
    }
    std::printf(
        "vfs-timing: resolve 内部: lookupSegment=%llu 次 目录枚举=%llu 次（全进程，含 find；"
        "负缓存命中=%llu）；resolve 分摊: 成功的 %llu 次共 %.3f ms（%.2fµs/次）· 失败的 %llu 次共 "
        "%.3f ms（%.2fµs/次）\n",
        static_cast<unsigned long long>(dc.segment_lookups),
        static_cast<unsigned long long>(dc.dir_enumerations),
        static_cast<unsigned long long>(dc.negative_hits),
        static_cast<unsigned long long>(t.f.resolve_ok), ms(t.f.resolve_ok_ns),
        us(t.f.resolve_ok != 0 ? t.f.resolve_ok_ns / t.f.resolve_ok : 0),
        static_cast<unsigned long long>(t.f.resolve_fail),
        ms(t.span.resolve > t.f.resolve_ok_ns ? t.span.resolve - t.f.resolve_ok_ns : 0),
        us(t.f.resolve_fail != 0
               ? (t.span.resolve > t.f.resolve_ok_ns ? t.span.resolve - t.f.resolve_ok_ns : 0) /
                     t.f.resolve_fail
               : 0));
    std::printf(
        "vfs-timing: ReadFile: 调用=%llu 整调用=%.2fµs/次 宿主读=%.2fµs/次；offset==0 的读=%llu 次 "
        "整调用=%.2fµs/次 宿主读=%.2fµs/次\n",
        static_cast<unsigned long long>(t.read_calls),
        us(t.read_calls != 0 ? t.read_ns / t.read_calls : 0),
        us(t.read_calls != 0 ? t.read_host_ns / t.read_calls : 0),
        static_cast<unsigned long long>(t.first_read_calls),
        us(t.first_read_calls != 0 ? t.first_read_ns / t.first_read_calls : 0),
        us(t.first_read_calls != 0 ? t.first_read_host_ns / t.first_read_calls : 0));
    std::printf("vfs-timing: 句柄表累计槽数=%llu（槽位从不复用；`shareViolation` 已改成只扫活文件句柄 ⇒ "
                "不再随这个数增长）\n",
                static_cast<unsigned long long>(s.handles_max));
    // ---- 按**帧**分组：同一帧里"间隔 >100 ms"会切成多组 ⇒ 打印前按帧号合并 ----
    //   ★ 为什么合并：与 `--profile-slow-frames` 的 `n=` 对得上，装载帧 / 点击帧才能一眼认出。
    std::vector<Group> by_frame;
    for (const Group& g : s.groups) {
        bool merged = false;
        for (Group& m : by_frame) {
            if (m.frame != g.frame) continue;
            m.start_ns = std::min(m.start_ns, g.start_ns);
            m.end_ns = std::max(m.end_ns, g.end_ns);
            m.t.calls += g.t.calls;
            addSpan(&m.t.span, g.t.span);
            addFacts(&m.t.f, g.t.f);
            m.t.read_calls += g.t.read_calls;
            m.t.read_ns += g.t.read_ns;
            m.t.read_host_ns += g.t.read_host_ns;
            merged = true;
            break;
        }
        if (!merged) by_frame.push_back(g);
    }
    std::sort(by_frame.begin(), by_frame.end(), [](const Group& a, const Group& b) {
        return a.t.span.total > b.t.span.total;
    });
    std::printf("vfs-timing: 帧分组（按合计降序 top-10；共 %zu 帧有 CreateFileA，%zu 个原始组）:\n",
                by_frame.size(), s.groups.size());
    const std::size_t n = by_frame.size() < 10 ? by_frame.size() : 10;
    for (std::size_t i = 0; i < n; ++i) {
        const Group& g = by_frame[i];
        std::printf(
            "vfs-timing:   #%zu frame=%-4llu calls=%-5llu span=%7.1fms resolve=%8.3f exists=%8.3f "
            "share=%7.3f cache=%7.3f openW=%9.3f total=%9.3f 真打开=%llu 缓存命中=%llu\n",
            i + 1, static_cast<unsigned long long>(g.frame), static_cast<unsigned long long>(g.t.calls),
            ms(g.end_ns - g.start_ns), ms(g.t.span.resolve), ms(g.t.span.exists), ms(g.t.span.share),
            ms(g.t.span.cache), ms(g.t.span.open), ms(g.t.span.total),
            static_cast<unsigned long long>(g.t.f.open_ok),
            static_cast<unsigned long long>(g.t.f.cache_hit));
    }
    std::fflush(stdout);
}

// 帧边界（宿主帧循环每帧一次）：把当前帧的打开收成一组。关档 ⇒ 一次静态 bool 判定就返回。
void frameBoundary(std::uint64_t frame) {
    if (!on()) return;
    closeGroup();
    state().frame = frame;  // 下一组（帧 frame+1）的编号从它起算
}

}  // namespace vfstime


// ---------------------------------------------------------------------------------------
// 现场检查 / 诊断
// ---------------------------------------------------------------------------------------
void requireMem(X86& cpu, const char* api) {
    if (!cpu.mem) shimAbort("kernel32", api, "cpu.mem 为空（Machine 没装配 guest 内存）");
}

void requireHandles(X86& cpu, const char* api) {
    requireMem(cpu, api);
    if (!cpu.handles) shimAbort("kernel32", api, "cpu.handles 为空（Machine 没装配句柄表）");
}

void requireVfs(X86& cpu, const char* api) {
    requireMem(cpu, api);
    if (!cpu.vfs) shimAbort("kernel32", api, "cpu.vfs 为空（Machine 没装配 VFS）");
    if (!cpu.vfs->ready()) {
        shimAbort("kernel32", api, "VFS 没有根（--game-dir 未设置）—— 文件与路径族无法回答任何路径");
    }
}

void requireCommitted(X86& cpu, std::uint32_t ea, std::size_t n, const char* api, const char* what) {
    if (ea == 0) shimAbort("kernel32", api, "%s 为 NULL", what);
    if (n == 0) return;
    if (!cpu.mem->committed(ea, n)) {
        shimAbort("kernel32", api, "%s = 0x%08X 起 %u 字节未提交（guest 缓冲区非法）", what, ea,
                  static_cast<unsigned>(n));
    }
}

// 路径类失败：设 last_error + 一行日志（返回值由调用方给）
// ★ 日志文本走 `guestPathForLog`（vfs.h 的唯一规则）：guest 内存里的 A 版路径是 CP932，
//   直接写进 UTF-8 的 stderr 会变成 `?V??`（2026-11-05 缺陷单）；已是 UTF-8 的文本原样。
void pathFailure(X86& cpu, const char* api, std::uint32_t code, const std::string& guest_path,
                 const std::string& why, LogLevel level = LogLevel::Warn) {
    cpu.shim.last_error = code;
    shimLogAt(level, LogFile, "kernel32", api, "\"%s\" ⇒ 失败 %u（%s）",
              guestPathForLog(guest_path).c_str(), code, why.c_str());
}

// ★ 写覆盖层（2026-11-05，`REQ-01M6KNBE5FP87DAC93ZRQ1K1DK`；口径见 runtime/vfs.h 文件上方）：
//   每一次**写**都把落点打进日志，⛔ 不做"静默写安装树"。
//   · 有 `--appdata` ⇒ 非特殊目录的写应落 `<--appdata>/Game/…`（`host_path` 在影子下）；
//     `install_tree` 为真 = 这条路径**只在安装树里**（只读）⇒ 调用方必须按"已存在 / 响亮失败"
//     处理，⛔ 不许写它。
//   · 没有 `--appdata` ⇒ **保持旧行为**（写仍落 `--game-dir`），但每次写都要**响亮**。
void logWriteTarget(X86& cpu, const char* api, const std::string& guest_path,
                    const std::string& host_path, bool install_tree) {
    if (!cpu.vfs->writeOverlayEnabled()) {
        shimLogWarn("kernel32", api,
                "⚠ 没有 --appdata ⇒ 写仍落到 --game-dir（\"%s\"）：安装树只读的口径不成立",
                guestPathForLog(guest_path).c_str());
        return;
    }
    if (!install_tree && cpu.vfs->isWriteOverlayPath(host_path)) {
        shimLogDebug("kernel32", api, "写 \"%s\" ⇒ 影子目录 \"%s\"（--game-dir 只读）",
                guestPathForLog(guest_path).c_str(), host_path.c_str());
    }
}

// ---------------------------------------------------------------------------------------
// 路径入参（A 版 = CP932 字节；W 版 = UTF-16）⇒ UTF-8
// ---------------------------------------------------------------------------------------
std::string pathFromCp932(const std::string& bytes, const char* api) {
    if (bytes.empty()) return {};
    std::size_t bad = 0;
    const std::u16string w = cp932ToWide(bytes, &bad);
    if (bad != 0) {
        shimLog("kernel32", api,
                "路径里有 %u 字节不是合法 CP932 ⇒ 已按 Windows 的宽松口径跳过（见文件头）",
                static_cast<unsigned>(bad));
    }
    std::size_t bad_utf16 = 0;
    return utf16ToUtf8(w, &bad_utf16);
}

std::string pathFromWide(const std::u16string& w) {
    std::size_t bad = 0;
    return utf16ToUtf8(w, &bad);
}

// ★ UTF-8 文本 → CP932 字节：唯一实现在 `runtime/cp932`（`utf8ToCp932`）。
//   本文件原有一份同义的局部 `cp932FromUtf8` —— 两处各拼一遍必然漂（2026-11-05 缺陷单：
//   日文 guest 路径乱码就是"A 版字节 / UTF-8 文本"在某一处混用了）。

// 把 CP932 字节写进 guest 缓冲：截断到 cap-1、保证 0 结尾，返回写入字节数（不含结尾 0）。
// ★ 截断走 `cp932Truncate`：**成对**丢双字节字符（⛔ 不留半个字符 —— 半个字符写进
//   `lpTempFileName` / `cFileName` 这类定长字段就是非法 CP932）。
std::uint32_t writeAnsiBuffer(X86& cpu, std::uint32_t ea, std::uint32_t cap,
                              const std::string& bytes, const char* api, const char* what) {
    const std::string clipped = cp932Truncate(bytes, static_cast<std::size_t>(cap) - 1u);
    const std::size_t n = clipped.size();
    requireCommitted(cpu, ea, n + 1u, api, what);
    if (n > 0) cpu.mem->writeBytes(ea, clipped.data(), n);
    cpu.mem->wr8(ea + static_cast<std::uint32_t>(n), 0);
    return static_cast<std::uint32_t>(n);
}

// ---------------------------------------------------------------------------------------
// 文件对象
// ---------------------------------------------------------------------------------------
struct FileState {
    std::FILE* fp = nullptr;
    // ★ C7：**只读内容缓存命中的句柄**（`fp == nullptr` 而 `cached` 非空）：
    //   内容在 `cached_data`（MMF / 堆，归 `cached` 的引用计数所有），游标是 `cached_pos`。
    //   ⚠ 一旦 `liftFileStream` 为 mmio 升级出真实 `FILE*`（`fp != nullptr`），这个句柄就
    //   **回到 `FILE*` 语义**（ReadFile / 定位都走 `fp`），`cached_pos` 不再被读。
    std::shared_ptr<const void> cached;
    const std::uint8_t* cached_data = nullptr;
    std::uint64_t cached_size = 0;
    std::uint64_t cached_pos = 0;
    std::string host_path;
    std::string guest_path;
    std::uint32_t share_mode = 0;
    // ★ 打开时 `dwDesiredAccess` 归一出来的读/写位（kAccessRead / kAccessWrite）。
    //   `access = 0`（只查属性的探针）⇒ 0：既不授予读/写，也不参与共享冲突。
    std::uint32_t access_mask = 0;
    // 下面两位是 access_mask 的缓存（ReadFile / WriteFile 的唯一判据；创建后不再改）
    bool readable = false;
    bool writable = false;
};

// 这个句柄是不是"从缓存内容读"（`fp` 为空 + 有条目）。一旦 mmio 升级出 `FILE*` ⇒ false。
bool cachedHandle(const FileState& st) { return st.fp == nullptr && st.cached != nullptr; }

// 当前读位置（缓存句柄 / `FILE*` 句柄各一条路径；语义与 `_ftelli64` 一致）
std::int64_t filePosition(const FileState& st) {
    if (cachedHandle(st)) return static_cast<std::int64_t>(st.cached_pos);
    return tellFile64(st.fp);
}

// 落位（缓存句柄只动游标；`FILE*` 句柄走宿主 seek）。失败 ⇒ false。
bool setFilePosition(FileState& st, std::int64_t pos) {
    if (cachedHandle(st)) {
        st.cached_pos = static_cast<std::uint64_t>(pos);
        return true;
    }
    return seekFile64(st.fp, pos, SEEK_SET) == 0;
}

struct FindState {
    std::vector<HostDirEntry> entries;
    std::size_t cursor = 0;
};

void destroyFile(void* p) {
    auto* st = static_cast<FileState*>(p);
    if (!st) return;
    if (st->fp) {
        std::fclose(st->fp);  // 折回/关闭都会 flush（CloseHandle 之后重开能读到写进去的字节）
        st->fp = nullptr;
    }
    delete st;
}

void destroyFind(void* p) { delete static_cast<FindState*>(p); }

FileState* fileOf(X86& cpu, std::uint32_t h, const char* api) {
    HandleEntry* e = cpu.handles->get(h);
    if (!e || !e->used) cpu.handles->invalidHandle(h, api);  // [[noreturn]]：打印后停
    if (e->kind != HandleKind::File || !e->payload) {
        cpu.shim.last_error = kErrInvalidHandle;
        shimLog("kernel32", api, "句柄 0x%08X 不是文件句柄（kind=%s）⇒ 失败", h,
                handleKindName(e->kind));
        return nullptr;
    }
    return static_cast<FileState*>(e->payload);
}

FindState* findOf(X86& cpu, std::uint32_t h, const char* api) {
    HandleEntry* e = cpu.handles->get(h);
    if (!e || !e->used) cpu.handles->invalidHandle(h, api);
    if (e->kind != HandleKind::Find || !e->payload) {
        cpu.shim.last_error = kErrInvalidHandle;
        shimLog("kernel32", api, "句柄 0x%08X 不是查找句柄（kind=%s）⇒ 失败", h,
                handleKindName(e->kind));
        return nullptr;
    }
    return static_cast<FindState*>(e->payload);
}

// 当前大小（不改文件指针）
bool sizeOfFile(const FileState& st, std::uint64_t* size) {
    if (cachedHandle(st)) {
        // 缓存句柄：大小 = 条目的大小（内容是从安装树那份字节来的；安装树只读 ⇒ 不会变）。
        // ★ 语义与 `fseek(END)+tell` 等价（原实现也是"当下"的大小）：同一份只读字节。
        *size = st.cached_size;
        return true;
    }
    if (!st.fp) return false;
    const std::int64_t cur = tellFile64(st.fp);
    if (cur < 0) return false;
    if (seekFile64(st.fp, 0, SEEK_END) != 0) return false;
    const std::int64_t end = tellFile64(st.fp);
    if (seekFile64(st.fp, cur, SEEK_SET) != 0) return false;
    if (end < 0) return false;
    *size = static_cast<std::uint64_t>(end);
    return true;
}

// 解析一条 guest 路径；失败时 why 带 vfs 的 tag（调用方用它映射错误码）
bool resolveGuest(X86& cpu, const std::string& guest_path, std::string* host, std::string* why,
                  bool must_exist, bool resolve_case) {
    host->clear();
    why->clear();
    if (guest_path.empty()) {
        *why = "[invalid] 空路径";
        return false;
    }
    return cpu.vfs->resolve(guest_path, host, why, must_exist, resolve_case);
}

// ★ 写目标的解析（`--game-dir` 只读的接缝；口径见 runtime/vfs.h 文件上方）：
//   · 有 `--appdata` ⇒ VFS 的写覆盖层（影子目录；已在安装树里的文件先 copy-up）；
//   · 没有 `--appdata` ⇒ **保持旧行为**（老 `resolve`，`legacy_must_exist` / `legacy_resolve_case`
//     按各 API 原来的口径传），`install_tree=true` 只用来提示"落点是安装树"（调用方打警告）。
bool resolveWriteTarget(X86& cpu, const std::string& guest_path, std::string* host,
                        bool* install_tree, std::string* why, const lift::VfsWriteOptions& opts,
                        bool legacy_must_exist) {
    host->clear();
    why->clear();
    *install_tree = false;
    if (guest_path.empty()) {
        *why = "[invalid] 空路径";
        return false;
    }
    if (cpu.vfs->writeOverlayEnabled()) {
        return cpu.vfs->resolveForWrite(guest_path, host, install_tree, why, opts);
    }
    *install_tree = true;
    // ★ **必须显式传 `VfsAccess::Write`**：默认的 `Read` 会命中读侧 bundle 层 ⇒ 删除 / 改名 /
    //   改属性 / 建目录会把发行方只读件当写目标（见 `runtime/vfs.h` 的 `setBundleDir`）。
    return cpu.vfs->resolve(guest_path, host, why, legacy_must_exist, /*resolve_case=*/true,
                            lift::VfsAccess::Write);
}

// 共享冲突判定（Windows 文档：**两个方向**都要看，且**只由访问位定义**）：
//   ① 新请求的 access 位里有哪一位是**已有句柄**的 share_mode 不允许的；
//   ② 已有句柄的 access 位里有哪一位是**新请求的** share_mode 不允许的。
// `access = 0` 的打开不请求任何访问位 ⇒ 两个方向都不产生冲突（真机里"只查属性"的探针可以并开）。
// ⚠ 只比**本族句柄表**里同宿主路径的活句柄：没有别的进程、也没有真文件锁；DELETE 位不建模。
bool shareViolation(X86& cpu, const std::string& host, std::uint32_t new_access,
                    std::uint32_t new_share, std::uint32_t skip_handle) {
    // ★ 只遍历**活文件句柄**（`HandleTable::liveFiles()`）：判据与"扫全表"逐条相同
    //   （旧实现跳过非 File / 已关闭的槽，正是这一份索引的补集），但代价从 O(累计槽数)
    //   降到 O(活文件句柄)。实测 SAVE11 一趟累计 5334 槽 / 活文件句柄 ~10 ⇒ 每次省 ~10 µs。
    //   ⛔ 别改回"按句柄值扫全表"：那会在长跑里越扫越慢（槽位从不复用）。
    for (const std::uint32_t h : cpu.handles->liveFiles()) {
        if (h == skip_handle) continue;
        const HandleEntry* e = cpu.handles->get(h);
        if (!e || !e->used) continue;
        if (e->kind != HandleKind::File || !e->payload) continue;
        const auto* other = static_cast<const FileState*>(e->payload);
        if (other->host_path != host) continue;
        // ① 新 access × 已有 share
        if ((new_access & ~other->share_mode & kAccessMask) != 0) return true;
        // ② 已有 access × 新 share
        if ((other->access_mask & ~new_share & kAccessMask) != 0) return true;
    }
    return false;
}

std::string guestFormOf(X86& cpu, const std::string& host, const std::string& fallback) {
    std::string g;
    if (cpu.vfs->toGuest(host, &g) && !g.empty()) return g;
    return fallback;
}

// ---------------------------------------------------------------------------------------
// CreateFileA / CreateFileW
// ---------------------------------------------------------------------------------------
void createFile(X86& cpu, ShimCall& call, bool wide) {
    const char* api = wide ? "CreateFileW" : "CreateFileA";
    requireHandles(cpu, api);
    requireVfs(cpu, api);
    // ★ 诊断：本次调用的分段计时（缺省档 `on == false` ⇒ 下面所有 `if (vt)` 都不进；见 vfstime 段）。
    vfstime::Probe vprobe(cpu.handles);
    const bool vt = vprobe.on;
    if (vt && vfstime::state().vfs == nullptr) vfstime::state().vfs = cpu.vfs;
    const std::string guest = wide ? pathFromWide(call.wstr(0)) : pathFromCp932(call.str(0), api);
    const std::uint32_t access = call.u32(1);
    const std::uint32_t share = call.u32(2);
    const std::uint32_t disposition = call.u32(4);
    const std::uint32_t flags = call.u32(5);
    // arg3 = lpSecurityAttributes / arg6 = hTemplateFile：不建模（偏差 4）

    if (guest.empty()) {
        pathFailure(cpu, api, kErrPathNotFound, guest, "[invalid] 空文件名");
        call.result = kInvalidHandleValue;
        return;
    }
    if (disposition < kCreateNew || disposition > kTruncateExisting) {
        cpu.shim.last_error = kErrInvalidParameter;
        shimLogWarn("kernel32", api, "dwCreationDisposition=%u 非法 ⇒ 返回 INVALID_HANDLE_VALUE",
                disposition);
        call.result = kInvalidHandleValue;
        return;
    }
    if ((flags & kFileFlagBackupSemantics) != 0) {
        shimLogDebug("kernel32", api,
                "dwFlagsAndAttributes=0x%08X 里的 FILE_FLAG_BACKUP_SEMANTICS 不建模：目录仍然打不开",
                flags);
    }
    // 偏差 3：另外三个 FILE_FLAG_* / FILE_ATTRIBUTE_* 也不建模，但**打开点各留一行记录**
    // （静态普查：全代码 0 个调用者传这三位；将来真有人传时这条是唯一的记录面）。
    if ((flags & kFileFlagDeleteOnClose) != 0) {
        shimLog("kernel32", api,
                "dwFlagsAndAttributes=0x%08X 含 FILE_FLAG_DELETE_ON_CLOSE(0x%08X)：不实现删除语义"
                "（见文件头偏差 3）",
                flags, kFileFlagDeleteOnClose);
    }
    if ((flags & kFileAttributeTemporary) != 0) {
        shimLogDebug("kernel32", api,
                "dwFlagsAndAttributes=0x%08X 含 FILE_ATTRIBUTE_TEMPORARY(0x%08X)：只是缓存提示，"
                "不建模（偏差 3）",
                flags, kFileAttributeTemporary);
    }
    if ((flags & kFileFlagOverlapped) != 0) {
        shimLogDebug("kernel32", api,
                "dwFlagsAndAttributes=0x%08X 含 FILE_FLAG_OVERLAPPED(0x%08X)：本线单线程同步 I/O，"
                "不建模（偏差 3）",
                flags, kFileFlagOverlapped);
    }

    // dwDesiredAccess 的完整解码：GENERIC_* 与具体的 FILE_*_DATA 位都要认。
    // ★ 文档："read, write, both or 0 to indicate neither" ⇒ `access = 0` 的句柄**什么都不授予**
    //   （只允许查询元数据），⛔ 不许再"按可读处理"。
    const bool want_append = (access & kFileAppendData) != 0;
    const bool want_read = (access & (kGenericRead | kGenericAll | kFileReadData)) != 0;
    const bool want_write =
        (access & (kGenericWrite | kGenericAll | kFileWriteData | kFileAppendData)) != 0;
    const std::uint32_t access_mask =
        (want_read ? kAccessRead : 0u) | (want_write ? kAccessWrite : 0u);
    if ((access & kFileDelete) != 0) {
        // 偏差 2：DELETE 访问位不建模（没有别的进程能删文件）
        shimLogDebug("kernel32", api, "dwDesiredAccess=0x%08X 含 DELETE(0x%08X)：不建模（见文件头偏差 2）",
                access, kFileDelete);
    }
    const bool must_exist = (disposition == kOpenExisting || disposition == kTruncateExisting);

    // ★ 虚拟只读文件（`Vfs::mountVirtualFile`；插件脚本 BIN 的 AAI/ALF）：
    //   纯读 + OPEN_EXISTING 才命中；写 / 创建 / 截断 / 删除一律响亮失败（⛔ 不落盘、⛔ 不静默 no-op）。
    //   句柄复用 C7 的**内存后备**形态（`cached` cookie + `cached_data` + `cached_size`）。
    if (cpu.vfs->hasVirtualFile(guest)) {
        const bool write_request = want_write || want_append || disposition != kOpenExisting;
        if (write_request) {
            pathFailure(cpu, api, kErrAccessDenied, guest,
                        "[virtual] 虚拟文件是只读的：写 / 创建 / 截断一律拒绝（不落盘）",
                        LogLevel::Warn);
            call.result = kInvalidHandleValue;
            return;
        }
        std::shared_ptr<const std::vector<std::uint8_t>> bytes;
        if (!cpu.vfs->virtualFile(guest, &bytes) || !bytes) {
            pathFailure(cpu, api, kErrFileNotFound, guest, "[virtual] 虚拟文件挂载表里找不到");
            call.result = kInvalidHandleValue;
            return;
        }
        auto* st = new FileState{};
        st->cached = bytes;
        st->cached_data = bytes->data();
        st->cached_size = bytes->size();
        st->cached_pos = 0;
        st->guest_path = guest;
        st->share_mode = share;
        st->access_mask = access_mask;
        st->readable = want_read;
        st->writable = false;
        const std::uint32_t h = cpu.handles->add(HandleKind::File, st->guest_path.c_str(), st);
        HandleEntry* entry = cpu.handles->get(h);
        if (!entry) {
            delete st;
            shimAbort("kernel32", api, "句柄表拒绝分配文件句柄（add 后立刻取不到 0x%08X）", h);
        }
        entry->destroy = &destroyFile;
        if (saveTraceEnabled() && isSaveTracePath(st->guest_path)) {
            saveTrace("CreateFileA \"%s\" virtual-readonly => h=0x%08X size=%llu", guest.c_str(), h,
                      static_cast<unsigned long long>(st->cached_size));
        }
        call.result = h;
        if (cpu.shims && cpu.shims->trace()) {
            shimLog("kernel32", api, "0x%08X ⇒ \"%s\"（虚拟只读文件，%llu 字节）", h, guest.c_str(),
                    static_cast<unsigned long long>(st->cached_size));
        }
        return;
    }

    // ★ 写覆盖层（`--game-dir` 只读）：**写请求**走 `resolveForWrite` —— 有 `--appdata` 时落到
    //   影子目录（已有文件先 copy-up），没有时保持旧行为（安装树，下面 `logWriteTarget` 打警告）。
    //   写意图 = 要写位，或 disposition 会创建 / 截断文件；`OPEN_EXISTING` + 只读 = 纯读。
    const bool write_intent = want_write || disposition != kOpenExisting;
    if (vt) vprobe.f.write_intent = write_intent ? 1u : 0u;
    std::string host;
    std::string why;
    bool install_tree = false;
    bool resolved = false;
    if (write_intent) {
        lift::VfsWriteOptions opts;
        opts.copy_up = want_write;  // 读改写（OPEN_ALWAYS / r+b）不丢安装树里的原内容
        opts.create_parents =
            (disposition == kCreateNew || disposition == kCreateAlways || disposition == kOpenAlways);
        resolved = cpu.vfs->resolveForWrite(guest, &host, &install_tree, &why, opts);
    } else {
        resolved = resolveGuest(cpu, guest, &host, &why, must_exist, /*resolve_case=*/true);
    }
    if (!resolved) {
        if (vt) {
            vprobe.f.resolve_fail = 1;
            vprobe.mark(&vfstime::Span::resolve);
        }
        if (saveTraceEnabled() && isSaveTracePath(guest)) {
            saveTrace("CreateFileA \"%s\" FAILED disp=%u why=%s", guest.c_str(), disposition,
                      why.c_str());
        }
        // ★ 这是**探测**（引擎先试外围文件，失败后再从 ALF 取）⇒ 只打一条 Debug。
        //   默认 `warn` 模式完全看不到；`--log-level debug` / `--log-cat file` 才看。
        //   真正的"所有回退都失败"由引擎后续的异常 / shimAbort 暴露，不靠这条。
        std::string reason = "dwCreationDisposition=" + std::to_string(disposition) + "（" +
                             (must_exist ? "必须已存在" : "允许不存在（可新建）") + "）；" + why;
        pathFailure(cpu, api, vfsErrorToWin32(why), guest, reason, LogLevel::Debug);
        call.result = kInvalidHandleValue;
        return;
    }
    if (vt) {
        vprobe.f.resolve_ok = 1;
        vprobe.mark(&vfstime::Span::resolve);
    }

    // ★ C7：只读安装树**内容缓存**的判定 —— **按性质**，⛔ 不看文件名 / 扩展名 / 目录名：
    //   ① 纯读（`dwDesiredAccess` 没有写位，含 APPEND）；② `OPEN_EXISTING`（不会创建 / 截断）；
    //   ③ 写覆盖层启用（= 安装树只读这条既有前提成立）；④ 解析结果在安装树之下（影子命中 / 特殊
    //   目录 / `--exe` overlay 都不缓存 —— 它们不是"运行期不变的安装树"）。
    const bool cache_eligible = want_read && !want_write && !want_append &&
                                disposition == kOpenExisting && cpu.vfs->writeOverlayEnabled() &&
                                cpu.vfs->readCacheEnabled() && cpu.vfs->isInstallTreePath(host);
    if (cache_eligible) {
        // 命中 ⇒ **跳过** `fs::exists` / `fs::is_directory` / 宿主 open；共享冲突判据仍按原样跑
        // （语义红线：错误码 32 不能变 —— 缓存只省"代价"，⛔ 不改"判据"）。
        std::shared_ptr<const void> cookie;
        Vfs::ReadCacheEntryView view;
        if (cpu.vfs->readCacheLookup(host, &cookie, &view)) {
            if (vt) {
                vprobe.f.cache_hit = 1;
                vprobe.mark(&vfstime::Span::cache);  // 查找代价（含那次校验 stat）
            }
            if (shareViolation(cpu, host, access_mask, share, 0)) {
                if (vt) {
                    vprobe.f.share = 1;
                    vprobe.mark(&vfstime::Span::share);
                }
                pathFailure(cpu, api, kErrSharingViolation, guest,
                            "新请求的访问位/共享位与同一路径上已打开句柄的共享模式冲突（双向判定）");
                call.result = kInvalidHandleValue;
                return;
            }
            if (vt) vprobe.mark(&vfstime::Span::share);
            auto* st = new FileState{};
            st->cached = std::move(cookie);
            st->cached_data = view.data;
            st->cached_size = view.size;
            st->cached_pos = 0;  // 与 `_wfopen_s(rb)` 一样：新打开的位置在 0
            st->host_path = host;
            st->guest_path = guestFormOf(cpu, host, guest);
            st->share_mode = share;
            st->access_mask = access_mask;
            st->readable = true;
            st->writable = false;
            const std::uint32_t h = cpu.handles->add(HandleKind::File, st->guest_path.c_str(), st);
            HandleEntry* entry = cpu.handles->get(h);
            if (!entry) {
                delete st;
                shimAbort("kernel32", api, "句柄表拒绝分配文件句柄（add 后立刻取不到 0x%08X）", h);
            }
            entry->destroy = &destroyFile;
            if (vt) vprobe.mark(&vfstime::Span::insert);
            call.result = h;
            if (cpu.shims && cpu.shims->trace()) {
                shimLog("kernel32", api, "0x%08X ⇒ \"%s\"（内容缓存命中，%llu 字节）", h, host.c_str(),
                        static_cast<unsigned long long>(st->cached_size));
            }
            return;
        }
        if (vt) vprobe.f.cache_miss = 1;
        if (vt) vprobe.mark(&vfstime::Span::cache);  // 未命中的查找代价（含那次校验 stat）
    }

    std::error_code ec;
    const fs::path hp = pathFromUtf8(host);
    const bool exists = fs::exists(hp, ec) && !ec;
    ec.clear();
    const bool is_dir = fs::is_directory(hp, ec) && !ec;
    if (vt) {
        vprobe.mark(&vfstime::Span::exists);
        vprobe.f.isdir = is_dir ? 1u : 0u;
    }
    if (is_dir) {
        // 真机：不带 FILE_FLAG_BACKUP_SEMANTICS 打开目录 ⇒ ERROR_ACCESS_DENIED（偏差 3）
        pathFailure(cpu, api, kErrAccessDenied, guest, "目标是目录，CreateFile 打不开目录");
        call.result = kInvalidHandleValue;
        return;
    }
    if (write_intent && want_write && install_tree && cpu.vfs->writeOverlayEnabled()) {
        // ★ 防御（VFS 的合同见 vfs.h）：**有写权**的目标必须已经 copy-up 到影子；能走到这里说明
        //   合同被破坏 ⇒ 响亮失败，⛔ 绝不把写落进安装树（旧行为会直接写 --game-dir）。
        pathFailure(cpu, api, kErrAccessDenied, guest,
                    "[overlay] 写目标仍是只读安装树（VFS 合同被破坏）⇒ 不打开");
        call.result = kInvalidHandleValue;
        return;
    }
    // ★ 写落点进日志（有 --appdata ⇒ 影子；没有 ⇒ 响亮警告）。放这里：目录 / 非法参数这些
    //   还没到"真的写"的分支不刷屏。
    if (write_intent) logWriteTarget(cpu, api, guest, host, install_tree);

    bool truncate = false;
    switch (disposition) {
        case kCreateNew:
            if (exists) {
                pathFailure(cpu, api, kErrFileExists, guest, "CREATE_NEW 但文件已存在");
                call.result = kInvalidHandleValue;
                return;
            }
            truncate = true;  // 新建 ⇒ 必然是空文件
            break;
        case kCreateAlways:
            truncate = true;
            break;
        case kOpenExisting:
            if (!exists) {
                pathFailure(cpu, api, kErrFileNotFound, guest, "OPEN_EXISTING 但文件不存在");
                call.result = kInvalidHandleValue;
                return;
            }
            break;
        case kOpenAlways:
            // 已存在时**不**截断（真机 OPEN_ALWAYS 也不截断；指针在 0）；不存在 ⇒ 新建空文件
            truncate = !exists;
            break;
        case kTruncateExisting:
        default:
            if (!exists) {
                pathFailure(cpu, api, kErrFileNotFound, guest, "TRUNCATE_EXISTING 但文件不存在");
                call.result = kInvalidHandleValue;
                return;
            }
            truncate = true;
            break;
    }

    // 文档：`CREATE_ALWAYS` / `OPEN_ALWAYS` 命中**已存在**的文件 ⇒ 函数仍**成功**，但
    // last-error 置 `ERROR_ALREADY_EXISTS(183)`（guest 用 `GetLastError()` 区分"首次运行 / 已有存档"；
    // 本作有 8 处 CREATE_ALWAYS + 1 处 OPEN_ALWAYS）。⛔ 其余 disposition 不置 183。
    const bool already_existed =
        exists && (disposition == kCreateAlways || disposition == kOpenAlways);

    // 文档：`TRUNCATE_EXISTING` 要求 `dwDesiredAccess` 含 `GENERIC_WRITE`；`CREATE_ALWAYS` 命中
    // **已存在**的文件也是"截断"，同样要求写权 ⇒ 只读意图不许把文件清空。
    // ⚠ `<待核>`：`access = 0` × {CREATE_ALWAYS 且文件不存在, CREATE_NEW, OPEN_ALWAYS} 的真机行为
    //   没有采样 ⇒ 这里只在"**真的会截断已有数据**"时拒绝（新建/不存在的分支不拦），
    //   夹具也只钉"宿主内容不变"，不把这个返回码当成真机语义。
    const bool truncates_existing = truncate && exists;
    if (truncates_existing && !want_write) {
        pathFailure(cpu, api, kErrAccessDenied, guest,
                    "要截断已有文件但 dwDesiredAccess 没有写权（需要 GENERIC_WRITE）");
        call.result = kInvalidHandleValue;
        return;
    }

    // 共享冲突：**双向**判定，且 `access = 0` 不参与（见 shareViolation 的说明与偏差 2）
    if (shareViolation(cpu, host, access_mask, share, 0)) {
        if (vt) {
            vprobe.f.share = 1;
            vprobe.mark(&vfstime::Span::share);
        }
        pathFailure(cpu, api, kErrSharingViolation, guest,
                    "新请求的访问位/共享位与同一路径上已打开句柄的共享模式冲突（双向判定）");
        call.result = kInvalidHandleValue;
        return;
    }
    if (vt) vprobe.mark(&vfstime::Span::share);

    // ★ 宿主 `FILE*` **一律用可读模式**打开：`GetFileSize` / `GetFileTime` / `SetFilePointer(Ex)`
    //   都要靠它 seek/tell；guest 可见的读/写权限由 `access_mask` 卡（见 readFile / writeFile）。
    const char* mode = nullptr;
    if (want_append) {
        mode = "a+b";
    } else if (truncate) {
        mode = "w+b";
    } else if (want_write) {
        mode = "r+b";
    } else {
        mode = "rb";  // 只查属性（access=0）或只读：宿主侧可读即可
    }
    std::FILE* fp = openHostFile(host, mode);
    if (!fp) {
        if (vt) {
            vprobe.f.open_fail = 1;
            vprobe.mark(&vfstime::Span::open);
        }
        const int e = errno;
        pathFailure(cpu, api, errnoToWin32(e), guest,
                    std::string("宿主打开失败（") + mode + "，errno=" + std::to_string(e) + "）");
        call.result = kInvalidHandleValue;
        return;
    }
    if (vt) {
        vprobe.f.open_ok = 1;
        vprobe.mark(&vfstime::Span::open);
    }
    // ★ C7：这次是**未命中** ⇒ 顺手把内容放进缓存（下一次同路径的只读 OPEN_EXISTING 直接命中）。
    //   ⚠ 只对够格的调用做（`cache_eligible`）；写 / 探测 / 影子一律不碰。小文件整块进堆
    //   （≤ 1 MiB），大文件只读 mmap（不读内容）。`fp` 的位置由 store 自己恢复。
    if (cache_eligible) {
        std::shared_ptr<const void> cookie;
        Vfs::ReadCacheEntryView view;
        (void)cpu.vfs->readCacheStore(host, fp, &cookie, &view);
        if (vt) vprobe.mark(&vfstime::Span::cache);
    }
    // ★ C6 失效点：这一打开**新建**了文件（`exists` 是解析后、打开前的宿主事实）⇒ 旧的
    //   负解析结论（[notfound] / [notdir]）作废。截断已有文件不改存在性 ⇒ 不需要。
    //   （父目录按需创建的那次失效在 `Vfs::shadowPathForSegments(create_dirs=true)` 里。）
    if (write_intent && !exists) cpu.vfs->invalidatePathCache();

    auto* st = new FileState{};
    st->fp = fp;
    st->host_path = host;
    st->guest_path = guestFormOf(cpu, host, guest);
    st->share_mode = share;
    st->access_mask = access_mask;
    st->readable = want_read;  // ⛔ 不再有 "|| (!want_write)"：access=0 不授予读
    st->writable = want_write;

    const std::uint32_t h = cpu.handles->add(HandleKind::File, st->guest_path.c_str(), st);
    HandleEntry* entry = cpu.handles->get(h);
    if (!entry) {
        std::fclose(fp);
        delete st;
        shimAbort("kernel32", api, "句柄表拒绝分配文件句柄（add 后立刻取不到 0x%08X）", h);
    }
    entry->destroy = &destroyFile;
    if (vt) vprobe.mark(&vfstime::Span::insert);
    call.result = h;
    if (saveTraceEnabled() && isSaveTracePath(st->guest_path)) {
        saveTrace("CreateFileA \"%s\" access=0x%08X share=0x%08X disp=%u want(read=%d,write=%d) "
                  "=> h=0x%08X host=\"%s\" mode=%s",
                  st->guest_path.c_str(), access, share, disposition, st->readable ? 1 : 0,
                  st->writable ? 1 : 0, h, host.c_str(), mode);
    }
    // ★ 成功路径上**唯一**写 last_error 的地方：文档明写这两个 disposition 命中已存在文件时置 183。
    //   其余情况**不碰** `last_error`（Win32 成功时也不清零，guest 见到的仍是上一次的遗留值）。
    if (already_existed) cpu.shim.last_error = kErrAlreadyExists;
    if (cpu.shims && cpu.shims->trace()) {
        // trace 已由 shim 框架打；这里只补一句"落到了哪个宿主文件"（确定性：宿主路径在 trace 里有意义）
        shimLog("kernel32", api, "0x%08X ⇒ \"%s\"（mode=%s）", h, host.c_str(), mode);
    }
}

void shimCreateFileA(X86& cpu, ShimCall& call) { createFile(cpu, call, false); }
void shimCreateFileW(X86& cpu, ShimCall& call) { createFile(cpu, call, true); }

// ---------------------------------------------------------------------------------------
// ReadFile / WriteFile / FlushFileBuffers
// ---------------------------------------------------------------------------------------
void readFile(X86& cpu, ShimCall& call) {
    const char* api = "ReadFile";
    requireHandles(cpu, api);
    // ★ 诊断：整次 ReadFile 的墙钟 + 其中宿主读的墙钟（缺省档零开销；见 vfstime 段）。
    struct ReadProbe {
        bool on = vfstime::on();
        std::uint64_t t0 = 0;
        std::uint64_t t = 0;
        std::uint64_t host = 0;
        std::int64_t off = -1;
        ReadProbe() {
            if (on) t0 = t = vfstime::nowNs();
        }
        void markHost() {
            if (!on) return;
            const std::uint64_t now = vfstime::nowNs();
            host += now - t;
            t = now;
        }
        ~ReadProbe() {
            if (!on) return;
            const std::uint64_t total = vfstime::nowNs() - t0;
            vfstime::Totals& a = vfstime::state().all;
            ++a.read_calls;
            a.read_ns += total;
            a.read_host_ns += host;
            if (off == 0) {
                ++a.first_read_calls;
                a.first_read_ns += total;
                a.first_read_host_ns += host;
            }
        }
    } rprobe;
    FileState* st = fileOf(cpu, call.u32(0), api);
    if (!st) {
        call.result = 0;
        return;
    }
    const std::uint32_t buf = call.u32(1);
    const std::uint32_t n = call.u32(2);
    const std::uint32_t out_ea = call.u32(3);
    const std::uint32_t overlapped = call.u32(4);
    if (overlapped != 0) {
        // 真机：非重叠句柄上 lpOverlapped 被忽略、位置仍取当前文件指针（本模拟器只开非重叠句柄）
        shimLog("kernel32", api,
                "lpOverlapped=0x%08X 非 NULL ⇒ 按非重叠句柄处理（位置仍取当前文件指针）", overlapped);
    }
    if (n == 0) {
        if (out_ea != 0) {
            requireCommitted(cpu, out_ea, 4, api, "lpNumberOfBytesRead");
            cpu.mem->wr32(out_ea, 0);
        }
        call.result = 1;  // 真机：0 字节读直接成功
        return;
    }
    if (!st->readable) {
        cpu.shim.last_error = kErrAccessDenied;
        shimLog("kernel32", api,
                "句柄 0x%08X 的访问位 0x%08X 不含读位（access=0 的只查属性句柄也不许读）⇒ 失败",
                call.u32(0), st->access_mask);
        call.result = 0;
        return;
    }
    requireCommitted(cpu, buf, n, api, "lpBuffer");
    if (out_ea != 0) requireCommitted(cpu, out_ea, 4, api, "lpNumberOfBytesRead");

    // ★ C7：内容缓存的句柄 ⇒ 直接从条目 `memcpy`（零系统调用）。
    //   语义与 `fread` 逐位一致：位置在 0 / 中途都只搬 `min(n, size - pos)` 字节；越过 EOF ⇒ 0；
    //   游标按实际搬走的字节推进；`got == 0` 不是错误（EOF 也是 TRUE + 0 字节）。
    if (cachedHandle(*st)) {
        const std::uint64_t pos = st->cached_pos;
        const std::uint64_t left = pos < st->cached_size ? st->cached_size - pos : 0;
        const std::size_t got = static_cast<std::size_t>(left < n ? left : n);
        if (rprobe.on) rprobe.off = static_cast<std::int64_t>(pos);
        if (got > 0) {
            // ⚠ 必须走 `writeBytes`（它带 guest 写的记账），⛔ 不要自己 memcpy 到 `host(ea)`
            //   —— 那会绕过 `lift_note_write`（与原来 `fread`→`writeBytes` 的路径不再等价）。
            cpu.mem->writeBytes(buf, st->cached_data + pos, got);
            st->cached_pos = pos + got;
        }
        rprobe.markHost();
        if (saveTraceEnabled() && isSaveTracePath(st->guest_path)) {
            saveTrace("ReadFile \"%s\" off=%lld len=%zu got=%zu cur=%lld（内容缓存）",
                      st->guest_path.c_str(), static_cast<long long>(pos), n, got,
                      static_cast<long long>(st->cached_pos));
        }
        if (out_ea != 0) cpu.mem->wr32(out_ea, static_cast<std::uint32_t>(got));
        if (cpu.windows != nullptr) {
            input::deliverFileRead(*cpu.windows, InputPoint::FileRead);
        }
        call.result = 1;
        return;
    }

    // C 标准：输出 → 输入之间必须有一个定位函数（否则是未定义行为）
    if (seekFile64(st->fp, 0, SEEK_CUR) != 0) {
        cpu.shim.last_error = kErrReadFault;
        shimLog("kernel32", api, "宿主定位失败（文件 0x%08X）⇒ 失败", call.u32(0));
        call.result = 0;
        return;
    }
    std::vector<std::uint8_t> tmp(n, 0);
    const std::int64_t off_before = tellFile64(st->fp);
    if (rprobe.on) rprobe.off = off_before;
    const std::size_t got = std::fread(tmp.data(), 1, n, st->fp);
    const std::int64_t off_after = tellFile64(st->fp);
    rprobe.markHost();
    if (saveTraceEnabled() && isSaveTracePath(st->guest_path)) {
        saveTrace("ReadFile \"%s\" off=%lld len=%zu got=%zu cur=%lld hex=%s",
                  st->guest_path.c_str(), static_cast<long long>(off_before), n, got,
                  static_cast<long long>(off_after), hexHead(tmp.data(), got).c_str());
    }
    if (got == 0 && std::ferror(st->fp)) {
        cpu.shim.last_error = kErrReadFault;
        shimLog("kernel32", api, "宿主读失败（%s）⇒ 失败", errnoText(errno).c_str());
        call.result = 0;
        return;
    }
    if (got > 0) cpu.mem->writeBytes(buf, tmp.data(), got);
    if (out_ea != 0) cpu.mem->wr32(out_ea, static_cast<std::uint32_t>(got));
    // ★ 投递层（S1）：`ReadFile` 是**事件源**（"一次 guest 读文件完成"），⛔ 不是输入读点。
    //   位置 = **成功返回之前**（失败 / 0 字节早退都不发事件）。S1 只有一次判空。
    if (cpu.windows != nullptr) {
        input::deliverFileRead(*cpu.windows, InputPoint::FileRead);
    }
    call.result = 1;  // EOF 也是 TRUE + 0 字节
}

void writeFile(X86& cpu, ShimCall& call) {
    const char* api = "WriteFile";
    requireHandles(cpu, api);
    FileState* st = fileOf(cpu, call.u32(0), api);
    if (!st) {
        call.result = 0;
        return;
    }
    const std::uint32_t buf = call.u32(1);
    const std::uint32_t n = call.u32(2);
    const std::uint32_t out_ea = call.u32(3);
    const std::uint32_t overlapped = call.u32(4);
    if (overlapped != 0) {
        shimLog("kernel32", api,
                "lpOverlapped=0x%08X 非 NULL ⇒ 按非重叠句柄处理（位置仍取当前文件指针）", overlapped);
    }
    if (n == 0) {
        if (out_ea != 0) {
            requireCommitted(cpu, out_ea, 4, api, "lpNumberOfBytesWritten");
            cpu.mem->wr32(out_ea, 0);
        }
        call.result = 1;
        return;
    }
    if (!st->writable) {
        cpu.shim.last_error = kErrAccessDenied;
        shimLog("kernel32", api,
                "句柄 0x%08X 的访问位 0x%08X 不含写位（access=0 的只查属性句柄也不许写）⇒ 失败",
                call.u32(0), st->access_mask);
        call.result = 0;
        return;
    }
    requireCommitted(cpu, buf, n, api, "lpBuffer");
    if (out_ea != 0) requireCommitted(cpu, out_ea, 4, api, "lpNumberOfBytesWritten");

    if (seekFile64(st->fp, 0, SEEK_CUR) != 0) {  // 输入 → 输出之间的定位函数
        cpu.shim.last_error = kErrWriteFault;
        shimLog("kernel32", api, "宿主定位失败（文件 0x%08X）⇒ 失败", call.u32(0));
        call.result = 0;
        return;
    }
    std::vector<std::uint8_t> tmp(n, 0);
    cpu.mem->readBytes(buf, tmp.data(), n);
    const std::int64_t off_before = tellFile64(st->fp);
    const std::size_t put = std::fwrite(tmp.data(), 1, n, st->fp);
    const std::int64_t off_after = tellFile64(st->fp);
    if (saveTraceEnabled() && isSaveTracePath(st->guest_path)) {
        saveTrace("WriteFile \"%s\" off=%lld len=%u put=%zu cur=%lld hex=%s",
                  st->guest_path.c_str(), static_cast<long long>(off_before),
                  static_cast<unsigned>(n), put, static_cast<long long>(off_after),
                  hexHead(tmp.data(), n).c_str());
    }
    if (put != n) {
        cpu.shim.last_error = kErrWriteFault;
        shimLog("kernel32", api, "宿主写失败（写入 %u/%u 字节，%s）⇒ 失败",
                static_cast<unsigned>(put), static_cast<unsigned>(n), errnoText(errno).c_str());
        call.result = 0;
        return;
    }
    if (std::fflush(st->fp) != 0) {
        cpu.shim.last_error = kErrWriteFault;
        shimLog("kernel32", api, "宿主 flush 失败（%s）⇒ 失败", errnoText(errno).c_str());
        call.result = 0;
        return;
    }
    if (out_ea != 0) cpu.mem->wr32(out_ea, n);
    call.result = 1;
}

void shimFlushFileBuffers(X86& cpu, ShimCall& call) {
    const char* api = "FlushFileBuffers";
    requireHandles(cpu, api);
    FileState* st = fileOf(cpu, call.u32(0), api);
    if (!st) {
        call.result = 0;
        return;
    }
    // 缓存句柄：没有宿主缓冲要刷（旧路径对只读 `FILE*` 也是 `fflush` 成功）⇒ 按成功返回。
    if (st->fp == nullptr) {
        call.result = 1;
        return;
    }
    if (std::fflush(st->fp) != 0) {
        cpu.shim.last_error = kErrWriteFault;
        shimLog("kernel32", api, "宿主 flush 失败（%s）⇒ 失败", errnoText(errno).c_str());
        call.result = 0;
        return;
    }
    call.result = 1;
}

// ---------------------------------------------------------------------------------------
// SetFilePointer / SetFilePointerEx / GetFileSize
// ---------------------------------------------------------------------------------------
// 自己算"基准 + distance"（⛔ 不靠宿主 `fseeko` 的 `errno == EINVAL` 判定负位置：
// POSIX 的 EINVAL 只在部分实现上覆盖"结果为负"，Windows 的 `_fseeki64` 没有承诺）。
//   返回 false ⇒ `why` 是给日志的理由，失败码由 `error` 带回（131 = 负位置，87 = 其它）。
// ★ 失败时**不调用宿主 seek** ⇒ 文件指针一定不动（与 `SetFilePointer` 文档的"not moved"一致）。
bool seekTarget(const FileState& st, std::int64_t distance, std::uint32_t method,
                std::int64_t* target, std::uint32_t* error, const char** why) {
    std::int64_t base = 0;
    if (method == kFileBegin) {
        base = 0;  // 文档把 liDistanceToMove 当 unsigned；本实现按二补码还原（与真机实现一致）
    } else if (method == kFileCurrent) {
        base = filePosition(st);
        if (base < 0) {
            *error = kErrInvalidParameter;
            *why = "宿主 tell 失败";
            return false;
        }
    } else if (method == kFileEnd) {
        std::uint64_t size = 0;
        if (!sizeOfFile(st, &size)) {
            *error = kErrInvalidParameter;
            *why = "宿主取文件大小失败（FILE_END 的基准拿不到）";
            return false;
        }
        base = static_cast<std::int64_t>(size);
    } else {
        *error = kErrInvalidParameter;
        *why = "dwMoveMethod 非法";
        return false;
    }
    // 溢出守卫：正负两个方向都先判，避免 `base + distance` 有符号溢出（UB）
    if (distance > 0 && base > INT64_MAX - distance) {
        *error = kErrInvalidParameter;
        *why = "目标位置溢出 64 位";
        return false;
    }
    if (distance < 0 && base < INT64_MIN - distance) {
        *error = kErrInvalidParameter;
        *why = "目标位置溢出 64 位";
        return false;
    }
    const std::int64_t want = base + distance;
    if (want < 0) {
        // 文档（SetFilePointer）："If a new file pointer is a negative value, the function fails,
        // the file pointer is not moved" ⇒ ERROR_NEGATIVE_SEEK(131)
        *error = kErrNegativeSeek;
        *why = "目标位置为负";
        return false;
    }
    *target = want;
    return true;
}

// 文档（SetFilePointer / SetFilePointerEx）：hFile 必须是带 `GENERIC_READ` 或 `GENERIC_WRITE` 的句柄。
// `access = 0` 的"只查属性"句柄不授予任何访问位 ⇒ 不许定位（FALSE + ERROR_ACCESS_DENIED(5)）。
bool seekAccessDenied(X86& cpu, const FileState* st, std::uint32_t h, const char* api) {
    if (st->access_mask != 0) return false;
    cpu.shim.last_error = kErrAccessDenied;
    shimLog("kernel32", api, "句柄 0x%08X 的访问位为 0（只查属性）⇒ 不许定位（错误 5）", h);
    return true;
}

void shimSetFilePointer(X86& cpu, ShimCall& call) {
    const char* api = "SetFilePointer";
    requireHandles(cpu, api);
    FileState* st = fileOf(cpu, call.u32(0), api);
    if (!st) {
        call.result = kInvalidSetFilePointer;
        return;
    }
    if (seekAccessDenied(cpu, st, call.u32(0), api)) {
        call.result = kInvalidSetFilePointer;
        return;
    }
    const std::uint32_t lo = call.u32(1);
    const std::uint32_t hi_ea = call.u32(2);
    const std::uint32_t method = call.u32(3);
    if (method > kFileEnd) {
        cpu.shim.last_error = kErrInvalidParameter;
        shimLog("kernel32", api, "dwMoveMethod=%u 非法（只支持 0/1/2）⇒ 返回 0xFFFFFFFF", method);
        call.result = kInvalidSetFilePointer;
        return;
    }
    std::int64_t distance = 0;
    if (hi_ea == 0) {
        // 没有高 32 位：只有 32 位、**按有符号**解释（真机：> 2 GiB 的偏移必须给 lpDistanceToMoveHigh）
        distance = static_cast<std::int64_t>(static_cast<std::int32_t>(lo));
    } else {
        requireCommitted(cpu, hi_ea, 4, api, "lpDistanceToMoveHigh");
        const std::uint32_t hi = cpu.mem->rd32(hi_ea);
        distance = static_cast<std::int64_t>((static_cast<std::uint64_t>(hi) << 32) |
                                            static_cast<std::uint64_t>(lo));
    }
    std::int64_t pos = 0;
    std::uint32_t err = kErrInvalidParameter;
    const char* why = "";
    if (!seekTarget(*st, distance, method, &pos, &err, &why)) {
        cpu.shim.last_error = err;
        shimLog("kernel32", api, "偏移 %lld（method=%u）不可用：%s ⇒ 返回 0xFFFFFFFF（指针不动）",
                static_cast<long long>(distance), method, why);
        call.result = kInvalidSetFilePointer;
        return;
    }
    // 目标位置已由自己算好且非负：宿主 seek 只负责落位（失败仍按 errno 兜底，见下）
    errno = 0;
    if (!setFilePosition(*st, pos)) {
        const int e = errno;
        cpu.shim.last_error = (e == EINVAL) ? kErrNegativeSeek : kErrInvalidParameter;
        shimLog("kernel32", api,
                "宿主定位失败（目标 %lld，method=%u，errno=%d）⇒ 返回 0xFFFFFFFF（宿主兜底判定）",
                static_cast<long long>(pos), method, e);
        call.result = kInvalidSetFilePointer;
        return;
    }
    if (hi_ea != 0) {
        cpu.mem->wr32(hi_ea, static_cast<std::uint32_t>(static_cast<std::uint64_t>(pos) >> 32));
    }
    if (saveTraceEnabled() && isSaveTracePath(st->guest_path)) {
        saveTrace("SetFilePointer \"%s\" distance=%lld method=%u => pos=%lld",
                  st->guest_path.c_str(), static_cast<long long>(distance), method,
                  static_cast<long long>(pos));
    }
    call.result = static_cast<std::uint32_t>(static_cast<std::uint64_t>(pos) & 0xFFFFFFFFull);
}

// ★ argc = 5（偏差 1）：x86 stdcall 下 LARGE_INTEGER 占两个栈槽，真机是 `SetFilePointerEx@20`。
//   栈布局：[0] hFile [1] li.lo [2] li.hi [3] lpNewFilePointer [4] dwMoveMethod
// ★ 文档要求 hFile 带 `GENERIC_READ` 或 `GENERIC_WRITE`：`access = 0` 的只查属性句柄 ⇒
//   FALSE + ERROR_ACCESS_DENIED(5)（与 `SetFilePointer` 共用 `seekAccessDenied`）。
void shimSetFilePointerEx(X86& cpu, ShimCall& call) {
    const char* api = "SetFilePointerEx";
    requireHandles(cpu, api);
    FileState* st = fileOf(cpu, call.u32(0), api);
    if (!st) {
        call.result = 0;
        return;
    }
    if (seekAccessDenied(cpu, st, call.u32(0), api)) {
        call.result = 0;
        return;
    }
    const std::uint32_t lo = call.u32(1);
    const std::uint32_t hi = call.u32(2);
    const std::uint32_t new_ptr = call.u32(3);
    const std::uint32_t method = call.u32(4);
    if (method > kFileEnd) {
        cpu.shim.last_error = kErrInvalidParameter;
        shimLog("kernel32", api, "dwMoveMethod=%u 非法（只支持 0/1/2）⇒ 返回 FALSE", method);
        call.result = 0;
        return;
    }
    if (new_ptr != 0) requireCommitted(cpu, new_ptr, 8, api, "lpNewFilePointer");
    const auto distance = static_cast<std::int64_t>((static_cast<std::uint64_t>(hi) << 32) |
                                                     static_cast<std::uint64_t>(lo));
    std::int64_t pos = 0;
    std::uint32_t err = kErrInvalidParameter;
    const char* why = "";
    if (!seekTarget(*st, distance, method, &pos, &err, &why)) {
        cpu.shim.last_error = err;
        shimLog("kernel32", api, "偏移 %lld（method=%u）不可用：%s ⇒ 返回 FALSE（指针不动）",
                static_cast<long long>(distance), method, why);
        call.result = 0;
        return;
    }
    errno = 0;
    if (!setFilePosition(*st, pos)) {
        const int e = errno;
        cpu.shim.last_error = (e == EINVAL) ? kErrNegativeSeek : kErrInvalidParameter;
        shimLog("kernel32", api,
                "宿主定位失败（目标 %lld，method=%u，errno=%d）⇒ 返回 FALSE（宿主兜底判定）",
                static_cast<long long>(pos), method, e);
        call.result = 0;
        return;
    }
    if (new_ptr != 0) {
        const auto u = static_cast<std::uint64_t>(pos);
        cpu.mem->wr32(new_ptr, static_cast<std::uint32_t>(u & 0xFFFFFFFFull));
        cpu.mem->wr32(new_ptr + 4u, static_cast<std::uint32_t>(u >> 32));
    }
    if (saveTraceEnabled() && isSaveTracePath(st->guest_path)) {
        saveTrace("SetFilePointerEx \"%s\" distance=%lld method=%u => pos=%lld",
                  st->guest_path.c_str(), static_cast<long long>(distance), method,
                  static_cast<long long>(pos));
    }
    call.result = 1;
}

void shimGetFileSize(X86& cpu, ShimCall& call) {
    const char* api = "GetFileSize";
    requireHandles(cpu, api);
    FileState* st = fileOf(cpu, call.u32(0), api);
    if (!st) {
        call.result = kInvalidHandleValue;
        return;
    }
    const std::uint32_t hi_ea = call.u32(1);
    if (hi_ea != 0) requireCommitted(cpu, hi_ea, 4, api, "lpFileSizeHigh");
    std::uint64_t size = 0;
    if (!sizeOfFile(*st, &size)) {
        cpu.shim.last_error = kErrAccessDenied;
        shimLog("kernel32", api, "宿主取大小失败（文件 0x%08X）⇒ 返回 0xFFFFFFFF", call.u32(0));
        call.result = kInvalidHandleValue;
        return;
    }
    if (hi_ea != 0) cpu.mem->wr32(hi_ea, static_cast<std::uint32_t>(size >> 32));
    call.result = static_cast<std::uint32_t>(size & 0xFFFFFFFFull);
}

// ---------------------------------------------------------------------------------------
// 属性 / 删除 / 改名 / 复制 / 目录
// ---------------------------------------------------------------------------------------
void shimGetFileAttributesA(X86& cpu, ShimCall& call) {
    const char* api = "GetFileAttributesA";
    requireVfs(cpu, api);
    const std::string guest = pathFromCp932(call.str(0), api);
    // ★ 虚拟只读文件：属性按普通文件（ARCHIVE）报；⛔ 不走 resolve（它返回宿主路径）。
    if (cpu.vfs->hasVirtualFile(guest)) {
        call.result = kAttrArchive;
        return;
    }
    std::string host;
    std::string why;
    if (!resolveGuest(cpu, guest, &host, &why, /*must_exist=*/true, /*resolve_case=*/true)) {
        pathFailure(cpu, api, vfsErrorToWin32(why), guest, why, LogLevel::Debug);
        call.result = kInvalidHandleValue;
        return;
    }
    std::error_code ec;
    const fs::file_status st = fs::status(pathFromUtf8(host), ec);
    if (ec || !fs::exists(st)) {
        pathFailure(cpu, api, kErrFileNotFound, guest, "[notfound] 宿主查状态失败或不存在", LogLevel::Debug);
        call.result = kInvalidHandleValue;
        return;
    }
    call.result = attributesOfStatus(st);
}

void shimSetFileAttributesA(X86& cpu, ShimCall& call) {
    const char* api = "SetFileAttributesA";
    requireVfs(cpu, api);
    const std::string guest = pathFromCp932(call.str(0), api);
    if (cpu.vfs->hasVirtualFile(guest)) {
        pathFailure(cpu, api, kErrAccessDenied, guest,
                    "[virtual] 虚拟文件是只读的：SetFileAttributesA 拒绝（⛔ 不落盘）", LogLevel::Warn);
        call.result = 0;
        return;
    }
    const std::uint32_t attrs = call.u32(1);
    std::string host;
    std::string why;
    bool install_tree = false;
    const bool overlay_on = cpu.vfs->writeOverlayEnabled();
    // ★ 改属性是**写**：有 --appdata 时先 copy-up（只改影子那份，⛔ 不改安装树）；
    //   没有 --appdata 时保持旧行为（安装树 + 警告）。
    lift::VfsWriteOptions opts;
    opts.copy_up = true;
    opts.create_parents = true;
    if (!resolveWriteTarget(cpu, guest, &host, &install_tree, &why, opts,
                            /*legacy_must_exist=*/true)) {
        pathFailure(cpu, api, vfsErrorToWin32(why), guest, why);
        call.result = 0;
        return;
    }
    if (overlay_on && install_tree) {
        // 目录没法 copy-up ⇒ 安装树里的目录是只读的；⛔ 不改安装树
        pathFailure(cpu, api, kErrAccessDenied, guest,
                    "[overlay] 安装树是只读的（目标是目录 / 无法 copy-up）⇒ 不改属性");
        call.result = 0;
        return;
    }
    logWriteTarget(cpu, api, guest, host, install_tree);
    const fs::path hp = pathFromUtf8(host);
    std::error_code ec;
    fs::file_status st = fs::status(hp, ec);
    if (ec || !fs::exists(st)) {
        pathFailure(cpu, api, kErrFileNotFound, guest, "[notfound] 宿主查状态失败或不存在");
        call.result = 0;
        return;
    }
    // 偏差 5：只模拟 READONLY（宿主写权限位），其余属性位不落盘
    const std::uint32_t modeled = kAttrReadOnly | kAttrArchive | kAttrNormal | kAttrDirectory;
    if ((attrs & ~modeled) != 0u) {
        shimLog("kernel32", api,
                "属性位 0x%08X 里的非 READONLY 部分不落盘（本模拟器只模拟只读位）",
                attrs & ~modeled);
    }
    fs::perms perms = st.permissions();
    if ((attrs & kAttrReadOnly) != 0u) {
        perms &= ~(fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write);
    } else {
        perms |= fs::perms::owner_write;
    }
    ec.clear();
    fs::permissions(hp, perms, ec);
    if (ec) {
        pathFailure(cpu, api, kErrAccessDenied, guest, "[io] 宿主改权限失败：" + ec.message());
        call.result = 0;
        return;
    }
    call.result = 1;
}

void shimDeleteFileA(X86& cpu, ShimCall& call) {
    const char* api = "DeleteFileA";
    requireVfs(cpu, api);
    const std::string guest = pathFromCp932(call.str(0), api);
    if (cpu.vfs->hasVirtualFile(guest)) {
        pathFailure(cpu, api, kErrAccessDenied, guest,
                    "[virtual] 虚拟文件是只读的：DeleteFileA 拒绝（⛔ 不落盘）", LogLevel::Warn);
        call.result = 0;
        return;
    }
    std::string host;
    std::string why;
    bool install_tree = false;
    const bool overlay_on = cpu.vfs->writeOverlayEnabled();
    lift::VfsWriteOptions opts;  // 删：不 copy-up、不建目录
    if (!resolveWriteTarget(cpu, guest, &host, &install_tree, &why, opts,
                            /*legacy_must_exist=*/true)) {
        const std::uint32_t code = vfsErrorToWin32(why);
        // "本来就不存在"是清理路径（引擎删临时文件 / 上次残留）⇒ 探测级；权限 / IO 仍 Warn。
        pathFailure(cpu, api, code, guest, why, code == kErrFileNotFound ? LogLevel::Debug : LogLevel::Warn);
        call.result = 0;
        return;
    }
    if (overlay_on && install_tree) {
        // ⛔ 安装树只读 + 没有 whiteout ⇒ 删除"只在安装树里"的文件必须响亮失败（不删安装树）
        const bool exists = cpu.vfs->isFile(guest) || cpu.vfs->isDirectory(guest);
        pathFailure(cpu, api, exists ? kErrAccessDenied : kErrFileNotFound, guest,
                    "[overlay] 安装树只读；影子目录里没有这条路径（没有 whiteout）⇒ 不删除");
        call.result = 0;
        return;
    }
    logWriteTarget(cpu, api, guest, host, install_tree);
    const fs::path hp = pathFromUtf8(host);
    std::error_code ec;
    if (fs::is_directory(hp, ec) && !ec) {
        pathFailure(cpu, api, kErrAccessDenied, guest, "目标是目录（DeleteFile 只删文件）");
        call.result = 0;
        return;
    }
    ec.clear();
    if (!fs::remove(hp, ec) || ec) {
        const std::uint32_t code = ec ? kErrAccessDenied : kErrFileNotFound;
        const std::string detail =
            ec ? ("[io] 宿主删除失败：" + ec.message()) : "[notfound] 什么都没删掉";
        pathFailure(cpu, api, code, guest, detail,
                    code == kErrFileNotFound ? LogLevel::Debug : LogLevel::Warn);
        call.result = 0;
        return;
    }
    // ★ C6 失效点：这次删除**拿掉了一条存在的路径**（影子 / AppData）⇒ 旧的负解析结论作废。
    cpu.vfs->invalidatePathCache();
    call.result = 1;
}

void shimMoveFileA(X86& cpu, ShimCall& call) {
    const char* api = "MoveFileA";
    requireVfs(cpu, api);
    const std::string src_guest = pathFromCp932(call.str(0), api);
    const std::string dst_guest = pathFromCp932(call.str(1), api);
    if (cpu.vfs->hasVirtualFile(src_guest) || cpu.vfs->hasVirtualFile(dst_guest)) {
        pathFailure(cpu, api, kErrAccessDenied, src_guest,
                    "[virtual] 虚拟文件是只读的：MoveFileA 拒绝（源 / 目标命中虚拟层，⛔ 不落盘）",
                    LogLevel::Warn);
        call.result = 0;
        return;
    }
    std::string src;
    std::string dst;
    std::string why;
    bool src_install = false;
    bool dst_install = false;
    const bool overlay_on = cpu.vfs->writeOverlayEnabled();
    lift::VfsWriteOptions opts;  // 改名：不 copy-up、不建目录（源 / 目标都必须在影子里）
    if (!resolveWriteTarget(cpu, src_guest, &src, &src_install, &why, opts,
                            /*legacy_must_exist=*/true)) {
        pathFailure(cpu, api, vfsErrorToWin32(why), src_guest, why);
        call.result = 0;
        return;
    }
    if (overlay_on && src_install) {
        // ⛔ 安装树只读：没有 whiteout ⇒ 不能把"只在安装树里"的文件搬走
        const bool exists = cpu.vfs->isFile(src_guest) || cpu.vfs->isDirectory(src_guest);
        pathFailure(cpu, api, exists ? kErrAccessDenied : kErrFileNotFound, src_guest,
                    "[overlay] 安装树只读；影子目录里没有源文件（没有 whiteout）⇒ 不改名");
        call.result = 0;
        return;
    }
    // 目标：可以不存在（不存在时 vfs 保留调用方拼写 = 创建语义）；已存在时按大小写不敏感命中
    if (!resolveWriteTarget(cpu, dst_guest, &dst, &dst_install, &why, opts,
                            /*legacy_must_exist=*/false)) {
        pathFailure(cpu, api, vfsErrorToWin32(why), dst_guest, why);
        call.result = 0;
        return;
    }
    if (overlay_on && dst_install) {
        // 安装树里已有同名目标 ⇒ MoveFile 不覆盖（真机也返回 ERROR_ALREADY_EXISTS）
        pathFailure(cpu, api, kErrAlreadyExists, dst_guest,
                    "目标已存在（MoveFile 不覆盖；安装树只读，不落盘）");
        call.result = 0;
        return;
    }
    logWriteTarget(cpu, api, dst_guest, dst, dst_install);
    std::error_code ec;
    if (fs::exists(pathFromUtf8(dst), ec) && !ec) {
        pathFailure(cpu, api, kErrAlreadyExists, dst_guest, "目标已存在（MoveFile 不覆盖）");
        call.result = 0;
        return;
    }
    ec.clear();
    fs::rename(pathFromUtf8(src), pathFromUtf8(dst), ec);
    if (ec) {
        pathFailure(cpu, api, kErrAccessDenied, src_guest, "[io] 宿主改名失败：" + ec.message());
        call.result = 0;
        return;
    }
    // ★ C6 失效点：源路径消失、目标路径出现 ⇒ 两条路径的旧负结论都作废。
    cpu.vfs->invalidatePathCache();
    call.result = 1;
}

void shimCopyFileA(X86& cpu, ShimCall& call) {
    const char* api = "CopyFileA";
    requireVfs(cpu, api);
    const std::string src_guest = pathFromCp932(call.str(0), api);
    const std::string dst_guest = pathFromCp932(call.str(1), api);
    const bool fail_if_exists = call.u32(2) != 0;
    std::string src;
    std::string dst;
    std::string why;
    bool dst_install = false;
    const bool overlay_on = cpu.vfs->writeOverlayEnabled();
    if (!resolveGuest(cpu, src_guest, &src, &why, /*must_exist=*/true, /*resolve_case=*/true)) {
        pathFailure(cpu, api, vfsErrorToWin32(why), src_guest, why);
        call.result = 0;
        return;
    }
    // 目标：可以不存在（不存在时 vfs 保留调用方拼写 = 创建语义）；已存在时按大小写不敏感命中
    // ★ 写覆盖层：目标走写目标解析 —— 安装树里已有同名文件时先 copy-up（复制到影子再覆盖），
    //   ⛔ 安装树本身一个字节都不改。
    lift::VfsWriteOptions opts;
    opts.copy_up = true;         // 覆盖已有文件：先 materialize 到影子
    opts.create_parents = true;  // 目标父目录按需镜像
    if (!resolveWriteTarget(cpu, dst_guest, &dst, &dst_install, &why, opts,
                            /*legacy_must_exist=*/false)) {
        pathFailure(cpu, api, vfsErrorToWin32(why), dst_guest, why);
        call.result = 0;
        return;
    }
    if (overlay_on && dst_install) {
        // 安装树里是目录 / 无法 copy-up 的东西 ⇒ CopyFile 也不能往它上面写
        pathFailure(cpu, api, kErrAccessDenied, dst_guest,
                    "[overlay] 目标是安装树里的只读对象（目录 / 不可 copy-up）⇒ 不复制");
        call.result = 0;
        return;
    }
    logWriteTarget(cpu, api, dst_guest, dst, dst_install);
    if (!cpu.vfs->isFile(src_guest)) {
        pathFailure(cpu, api, kErrFileNotFound, src_guest, "[notfound] 源不是文件");
        call.result = 0;
        return;
    }
    std::error_code ec;
    const fs::copy_options opt =
        fail_if_exists ? fs::copy_options::none : fs::copy_options::overwrite_existing;
    fs::copy_file(pathFromUtf8(src), pathFromUtf8(dst), opt, ec);
    if (ec) {
        const bool existed = fs::exists(pathFromUtf8(dst), ec) && !ec;
        const std::uint32_t code = (fail_if_exists && existed) ? kErrFileExists : kErrAccessDenied;
        pathFailure(cpu, api, code, src_guest, "[io] 宿主复制失败：" + ec.message());
        call.result = 0;
        return;
    }
    // ★ C6 失效点：目标路径出现（AppData 目标不经影子解析；影子目标上面的 copy-up 分支也会 +1 代）。
    cpu.vfs->invalidatePathCache();
    // 偏差 7：本线用宿主 `copy_file` ⇒ 只复制内容；属性 / 时间戳不复制（真机 `CopyFile` 会复制
    // 属性）。成功路径留一行 Debug，便于核对"存档时间戳被读"类问题。
    shimLogDebug("kernel32", api,
            "已复制 \"%s\" → \"%s\"：只复制内容；属性 / 时间戳不复制（见文件头偏差 7）",
            src_guest.c_str(), dst_guest.c_str());
    call.result = 1;
}

void shimCreateDirectoryA(X86& cpu, ShimCall& call) {
    const char* api = "CreateDirectoryA";
    requireVfs(cpu, api);
    const std::string guest = pathFromCp932(call.str(0), api);
    std::string host;
    std::string why;
    bool install_tree = false;
    const bool overlay_on = cpu.vfs->writeOverlayEnabled();
    if (overlay_on) {
        // ★ 覆盖层只在"会新建"的路径上镜像父目录 —— 父目录必须**在 guest 世界里**存在
        //   （影子 ∪ 安装树）；否则真机语义是 ERROR_PATH_NOT_FOUND(3)，⛔ 不凭覆盖层凭空造出
        //   整条链（那会把"引擎拼错路径"变成"悄悄成功"）。
        const std::string parent = lift::Vfs::parentGuest(guest);
        if (!parent.empty() && !cpu.vfs->isDirectory(parent)) {
            pathFailure(cpu, api, kErrPathNotFound, guest, "[notdir] 父目录不存在");
            call.result = 0;
            return;
        }
    }
    // 目录名：可以不存在（不存在时 vfs 保留调用方拼写 = 创建语义）；已存在时按大小写不敏感命中
    lift::VfsWriteOptions opts;
    opts.create_parents = true;  // 影子侧镜像父目录
    if (!resolveWriteTarget(cpu, guest, &host, &install_tree, &why, opts,
                            /*legacy_must_exist=*/false)) {
        pathFailure(cpu, api, vfsErrorToWin32(why), guest, why);
        call.result = 0;
        return;
    }
    if (overlay_on && install_tree) {
        // 安装树里已有同名的东西（文件 / 目录）⇒ 真机语义 = ERROR_ALREADY_EXISTS；⛔ 不动安装树
        pathFailure(cpu, api, kErrAlreadyExists, guest,
                    "目标已存在于安装树（CreateDirectory 不覆盖；安装树只读）");
        call.result = 0;
        return;
    }
    logWriteTarget(cpu, api, guest, host, install_tree);
    const fs::path hp = pathFromUtf8(host);
    std::error_code ec;
    if (fs::exists(hp, ec) && !ec) {
        pathFailure(cpu, api, kErrAlreadyExists, guest, "目标已存在（CreateDirectory 不覆盖）");
        call.result = 0;
        return;
    }
    ec.clear();
    if (!fs::create_directory(hp, ec) || ec) {
        pathFailure(cpu, api, kErrPathNotFound, guest,
                    ec ? ("[io] 宿主建目录失败：" + ec.message()) : "[notdir] 父目录不存在");
        call.result = 0;
        return;
    }
    // ★ C6 失效点：目录出现（影子 / AppData 都算）⇒ 旧负结论作废。
    cpu.vfs->invalidatePathCache();
    call.result = 1;
}

void shimRemoveDirectoryA(X86& cpu, ShimCall& call) {
    const char* api = "RemoveDirectoryA";
    requireVfs(cpu, api);
    const std::string guest = pathFromCp932(call.str(0), api);
    std::string host;
    std::string why;
    bool install_tree = false;
    const bool overlay_on = cpu.vfs->writeOverlayEnabled();
    lift::VfsWriteOptions opts;  // 删目录：不 copy-up、不建目录
    if (!resolveWriteTarget(cpu, guest, &host, &install_tree, &why, opts,
                            /*legacy_must_exist=*/true)) {
        pathFailure(cpu, api, vfsErrorToWin32(why), guest, why);
        call.result = 0;
        return;
    }
    if (overlay_on && install_tree) {
        // ⛔ 安装树只读：只能在影子里存在 / 空的目录才能删（没有 whiteout）
        pathFailure(cpu, api, kErrAccessDenied, guest,
                    "[overlay] 安装树是只读的；影子目录里没有这个目录（没有 whiteout）⇒ 不删除");
        call.result = 0;
        return;
    }
    logWriteTarget(cpu, api, guest, host, install_tree);
    const fs::path hp = pathFromUtf8(host);
    std::error_code ec;
    if (!fs::is_directory(hp, ec) || ec) {
        pathFailure(cpu, api, kErrDirectory, guest, "[notdir] 不是目录");
        call.result = 0;
        return;
    }
    ec.clear();
    if (!fs::is_empty(hp, ec) || ec) {
        pathFailure(cpu, api, kErrDirNotEmpty, guest, "[io] 目录非空（RemoveDirectory 只删空目录）");
        call.result = 0;
        return;
    }
    ec.clear();
    if (!fs::remove(hp, ec) || ec) {
        pathFailure(cpu, api, kErrAccessDenied, guest, "[io] 宿主删目录失败");
        call.result = 0;
        return;
    }
    // ★ C6 失效点：目录消失 ⇒ 旧负结论作废。
    cpu.vfs->invalidatePathCache();
    call.result = 1;
}

// ---------------------------------------------------------------------------------------
// 当前目录
// ---------------------------------------------------------------------------------------
void getCurrentDirectory(X86& cpu, ShimCall& call, bool wide) {
    const char* api = wide ? "GetCurrentDirectoryW" : "GetCurrentDirectoryA";
    requireMem(cpu, api);
    requireVfs(cpu, api);
    const std::uint32_t cap = call.u32(0);
    const std::uint32_t buf = call.u32(1);
    // 缺省 cwd = guestRoot（vfs.h 的合同）⇒ 这里读 vfs 的 getter，空就退回根
    const std::string guest =
        cpu.vfs->guestCwd().empty() ? cpu.vfs->guestRoot() : cpu.vfs->guestCwd();

    if (wide) {
        const std::u16string w = utf8ToUtf16(guest, nullptr);
        const std::uint32_t need = static_cast<std::uint32_t>(w.size()) + 1u;
        if (cap < need) {
            cpu.shim.last_error = kErrInsufficientBuffer;
            shimLog("kernel32", api, "缓冲区 %u 个字符不够（需要 %u）⇒ 返回所需长度 + 错误 122", cap,
                    need);
            call.result = need;
            return;
        }
        requireCommitted(cpu, buf, need * 2u, api, "lpBuffer");
        for (std::uint32_t i = 0; i < static_cast<std::uint32_t>(w.size()); ++i) {
            cpu.mem->wr16(buf + i * 2u, static_cast<std::uint16_t>(w[i]));
        }
        cpu.mem->wr16(buf + static_cast<std::uint32_t>(w.size()) * 2u, 0);
        call.result = static_cast<std::uint32_t>(w.size());
        return;
    }

    std::size_t bad = 0;
    const std::string bytes = utf8ToCp932(guest, &bad);
    if (bad != 0) {
        shimLog("kernel32", api, "当前目录 \"%s\" 里有 %u 个字符不能编成 CP932（已写 '?'）",
                guest.c_str(), static_cast<unsigned>(bad));
    }
    const std::uint32_t need = static_cast<std::uint32_t>(bytes.size()) + 1u;
    if (cap < need) {
        cpu.shim.last_error = kErrInsufficientBuffer;
        shimLog("kernel32", api, "缓冲区 %u 字节不够（需要 %u）⇒ 返回所需长度 + 错误 122", cap, need);
        call.result = need;
        return;
    }
    writeAnsiBuffer(cpu, buf, cap, bytes, api, "lpBuffer");
    call.result = static_cast<std::uint32_t>(bytes.size());
}

void shimGetCurrentDirectoryA(X86& cpu, ShimCall& call) { getCurrentDirectory(cpu, call, false); }
void shimGetCurrentDirectoryW(X86& cpu, ShimCall& call) { getCurrentDirectory(cpu, call, true); }

void shimSetCurrentDirectoryA(X86& cpu, ShimCall& call) {
    const char* api = "SetCurrentDirectoryA";
    requireVfs(cpu, api);
    const std::string guest = pathFromCp932(call.str(0), api);
    std::string host;
    std::string why;
    if (!resolveGuest(cpu, guest, &host, &why, /*must_exist=*/true, /*resolve_case=*/true)) {
        pathFailure(cpu, api, vfsErrorToWin32(why), guest, why);
        call.result = 0;
        return;
    }
    std::error_code ec;
    if (!fs::is_directory(pathFromUtf8(host), ec) || ec) {
        pathFailure(cpu, api, kErrPathNotFound, guest, "[notdir] 目标不是目录");
        call.result = 0;
        return;
    }
    cpu.vfs->setGuestCwd(cpu.vfs->absoluteGuest(guest));
    call.result = 1;
}

// ---------------------------------------------------------------------------------------
// 临时目录 / 临时文件名
// ---------------------------------------------------------------------------------------
// ★ 2026-11-05：临时目录 = guest 的 `C:\Users\Amayui\AppData\Local\Temp`（与 `TEMP` / `TMP`
//   环境变量、`GetTempPathA` **同源**，见 vfs.h），宿主落在 `<--appdata>/Local/Temp`。
//   ⛔ 不再退回 `--game-dir/.lift-tmp`：那是对**安装树**的写（验收红线）。
//   没有 `--appdata` ⇒ 响亮失败（没有 TEMP 就没有临时目录；⛔ 不指向宿主真实 Temp）。
bool tempDirHost(X86& cpu, const char* api, std::string* host, std::string* guest) {
    if (!cpu.vfs || cpu.vfs->appDataDir().empty()) {
        shimLog("kernel32", api, "没有 --appdata ⇒ 没有临时目录（⛔ 不写 --game-dir，也不指向宿主 Temp）");
        return false;
    }
    const std::string guest_tmp = lift::guestTempDirText();
    std::string why;
    // 首次使用时把 `<--appdata>/Local/Temp` 建出来（`resolve` 只解析、不建目录）
    if (!cpu.vfs->makeSureDirectoryPathExists(guest_tmp + "\\", &why)) {
        shimLog("kernel32", api, "临时目录 \"%s\" 建不出来：%s", guest_tmp.c_str(), why.c_str());
        return false;
    }
    std::string h;
    if (!cpu.vfs->resolve(guest_tmp, &h, &why, /*must_exist=*/true, /*resolve_case=*/true)) {
        shimLog("kernel32", api, "临时目录 \"%s\" 解析失败：%s", guest_tmp.c_str(), why.c_str());
        return false;
    }
    *host = h;
    *guest = guest_tmp;
    return true;
}

void shimGetTempPathA(X86& cpu, ShimCall& call) {
    const char* api = "GetTempPathA";
    requireMem(cpu, api);
    requireVfs(cpu, api);
    const std::uint32_t cap = call.u32(0);
    const std::uint32_t buf = call.u32(1);
    std::string host;
    std::string guest;
    if (!tempDirHost(cpu, api, &host, &guest)) {
        cpu.shim.last_error = kErrPathNotFound;
        call.result = 0;
        return;
    }
    std::size_t bad = 0;
    const std::string bytes = utf8ToCp932(guest + "\\", &bad);
    if (bad != 0) {
        shimLog("kernel32", api, "临时目录路径里有 %u 个字符不能编成 CP932（已写 '?'）",
                static_cast<unsigned>(bad));
    }
    const std::uint32_t need = static_cast<std::uint32_t>(bytes.size()) + 1u;
    if (buf == 0) {
        // 两个参数分开看：`nBufferLength == 0` 是文档认可的"问大小"形态（返回值 > nBufferLength ⇒
        // 所需长度），`nBufferLength != 0` 而 `lpBuffer == NULL` 在真机上是写空指针（AV）；
        // 本模拟器按宿主安全口径改成 0 + ERROR_INVALID_PARAMETER（与 GetFullPathNameA 一致）。
        if (cap == 0) {
            call.result = need;
            return;
        }
        cpu.shim.last_error = kErrInvalidParameter;
        shimLog("kernel32", api, "lpBuffer 为 NULL 但 nBufferLength=%u ≠ 0 ⇒ 返回 0 + 错误 87", cap);
        call.result = 0;
        return;
    }
    if (cap < need) {
        cpu.shim.last_error = kErrInsufficientBuffer;
        shimLog("kernel32", api, "缓冲区 %u 字节不够（需要 %u）⇒ 返回所需长度 + 错误 122", cap, need);
        call.result = need;
        return;
    }
    writeAnsiBuffer(cpu, buf, cap, bytes, api, "lpBuffer");
    call.result = static_cast<std::uint32_t>(bytes.size());  // 真机：长度**不含**结尾 0
}

void shimGetTempFileNameA(X86& cpu, ShimCall& call) {
    const char* api = "GetTempFileNameA";
    requireMem(cpu, api);
    requireVfs(cpu, api);
    const std::uint32_t dir_ea = call.u32(0);
    const std::string prefix = pathFromCp932(call.str(1), api);
    // ★ uUnique 是**入参语义**（不是"忽略"）：非 0 ⇒ 用调用方的值、不创建、返回原值。
    //   uUnique == 0 才有"从空号里找一个"的行为（起点 0 是本模拟器的**有意偏差**，见文件头偏差 8）。
    const std::uint32_t u_unique = call.u32(2);
    const std::uint32_t out_ea = call.u32(3);
    requireCommitted(cpu, out_ea, kFdFileNameChars, api, "lpTempFileName");

    // lpPathName 能用就用（通常是 GetTempPathA 的返回值）；不能就退回 .lift-tmp
    std::string host_dir;
    std::string guest_dir;
    std::string why;
    bool used_arg = false;
    const std::string dir_arg = call.str(0);
    if (dir_ea != 0) {
        const std::string dir_guest = pathFromCp932(dir_arg, api);
        if (!dir_guest.empty() &&
            resolveGuest(cpu, dir_guest, &host_dir, &why, /*must_exist=*/true, /*resolve_case=*/true)) {
            std::error_code ec;
            if (fs::is_directory(pathFromUtf8(host_dir), ec) && !ec) {
                used_arg = true;
                cpu.vfs->toGuest(host_dir, &guest_dir);
            } else {
                why = "[notdir] 不是目录";
            }
        } else if (why.empty()) {
            why = "[invalid] 空路径";
        }
        if (!used_arg) {
            // ★ 日志写**转码后**的文本（`dir_guest`），⛔ 不把 guest 的 CP932 字节直接塞进宿主日志：
            //   日志流是 UTF-8，塞 CP932 字节会打出乱码（2026-11-05 缺陷单的同一根因）。
            shimLog("kernel32", api, "lpPathName \"%s\" 不可用（%s）⇒ 退回 TEMP（<--appdata>/Local/Temp）",
                    dir_guest.empty() ? "<空>" : dir_guest.c_str(), why.c_str());
        }
    }
    if (!used_arg && !tempDirHost(cpu, api, &host_dir, &guest_dir)) {
        cpu.shim.last_error = kErrPathNotFound;
        call.result = 0;
        return;
    }
    if (guest_dir.empty() && !cpu.vfs->toGuest(host_dir, &guest_dir)) guest_dir = cpu.vfs->guestRoot();

    // 文档：`<pre>` 只取 lpPrefixString 的**前 3 个字符**；空前缀给 "tmp"
    const std::string safe_prefix = (prefix.empty() ? std::string("tmp") : prefix).substr(0, 3);

    // 把 `<guest_dir>\<name>` 写进 lpTempFileName（CP932，超过 MAX_PATH 留日志）
    const auto writeTempName = [&](const std::string& name) {
        const std::string guest_path = guest_dir + (guest_dir.empty() ? "" : "\\") + name;
        std::size_t bad = 0;
        const std::string bytes = utf8ToCp932(guest_path, &bad);
        if (bad != 0) {
            shimLog("kernel32", api, "临时文件名里有 %u 个字符不能编成 CP932（已写 '?'）",
                    static_cast<unsigned>(bad));
        }
        if (bytes.size() >= kFdFileNameChars) {
            shimLog("kernel32", api, "临时文件全路径 %u 字节超过 MAX_PATH(260) ⇒ 截断",
                    static_cast<unsigned>(bytes.size()));
        }
        writeAnsiBuffer(cpu, out_ea, kFdFileNameChars, bytes, api, "lpTempFileName");
    };

    if (u_unique != 0) {
        // 文档：uUnique != 0 ⇒ **只生成名字、不创建文件**（"GetTempFileName is not able to
        // guarantee that the file name is unique"），返回 uUnique 本身；只有低 16 位进名字。
        char num[8] = {};
        std::snprintf(num, sizeof(num), "%04X", static_cast<unsigned>(u_unique & 0xFFFFu));
        const std::string name = safe_prefix + num + ".TMP";
        writeTempName(name);
        shimLog("kernel32", api,
                "uUnique=0x%08X != 0 ⇒ 名字 \"%s\"（不创建文件）、返回原值（低 16 位进名字）",
                u_unique, name.c_str());
        call.result = u_unique;
        return;
    }

    if (!cpu.vfs->writeOverlayEnabled()) {
        shimLog("kernel32", api,
                "⚠ 没有 --appdata ⇒ 临时文件仍落到 --game-dir（安装树只读的口径不成立）");
    }
    // uUnique == 0：从 0 起找第一个空号（**有意偏差**：真机从系统时间起），并创建那个空文件
    for (std::uint32_t i = 0; i <= 0xFFFFu; ++i) {
        char num[8] = {};
        std::snprintf(num, sizeof(num), "%04X", static_cast<unsigned>(i));
        const std::string name = safe_prefix + num + ".TMP";
        fs::path target = pathFromUtf8(host_dir) / pathFromUtf8(name);
        std::string shadow_guest;  // 非空 = 这一轮创建会落到影子目录（成功后打一行）
        std::string shadow_host;
        // ★ 写覆盖层：临时文件也是**写** —— 落点本来在安装树时改到影子（⛔ 不写安装树）。
        //   AppData 的 TEMP（`<--appdata>/Local/Temp`）走原映射，不受影响。
        if (cpu.vfs->writeOverlayEnabled()) {
            const std::string candidate_guest =
                guest_dir.empty() ? name : (guest_dir + "\\" + name);
            std::string target_host;
            std::string why;
            bool install_tree = false;
            lift::VfsWriteOptions wopts;
            wopts.create_parents = true;
            if (!cpu.vfs->resolveForWrite(candidate_guest, &target_host, &install_tree, &why, wopts)) {
                cpu.shim.last_error = vfsErrorToWin32(why);
                shimLog("kernel32", api, "候选 \"%s\" 的写目标解析失败（%s）⇒ 返回 0",
                        candidate_guest.c_str(), why.c_str());
                call.result = 0;
                return;
            }
            if (install_tree) continue;  // 安装树里已有同名（只读）⇒ 当作"这个名字被占用"
            target = pathFromUtf8(target_host);
            if (cpu.vfs->isWriteOverlayPath(target_host)) {
                shadow_guest = candidate_guest;
                shadow_host = target_host;
            }
        }
        std::error_code ec;
        if (fs::exists(target, ec) && !ec) continue;
        // 真机 GetTempFileName 在 uUnique==0 时**创建**这个空文件
        std::FILE* fp = openHostFile(pathToUtf8(target), "wb");
        if (!fp) {
            cpu.shim.last_error = errnoToWin32(errno);
            shimLog("kernel32", api, "创建 \"%s\" 失败（errno=%d）⇒ 返回 0", name.c_str(), errno);
            call.result = 0;
            return;
        }
        std::fclose(fp);
        // ★ C6 失效点：这个 API **真的创建**了那个 0 字节文件（AppData 的 Temp 不经影子解析）。
        cpu.vfs->invalidatePathCache();
        if (!shadow_guest.empty()) {
            shimLogDebug("kernel32", api, "写 \"%s\" ⇒ 影子目录 \"%s\"（--game-dir 只读）",
                    shadow_guest.c_str(), shadow_host.c_str());
        }
        writeTempName(name);
        // 偏差 8：uUnique==0 的序号是**本线有意偏差** —— 确定性从 0 起找空号（真机从系统时间起）。
        // 成功路径留一行 Info（序号 + guest 全路径），否则这条 SCOPE 点名的偏差在运行时不可见。
        const std::string guest_path = guest_dir + (guest_dir.empty() ? "" : "\\") + name;
        shimLog("kernel32", api,
                "uUnique=0 ⇒ 序号 %u、全路径 \"%s\"（本线确定性从 0 起；真机从系统时间起）",
                i, guest_path.c_str());
        call.result = i;
        return;
    }
    cpu.shim.last_error = kErrFileExists;
    shimLog("kernel32", api, "0x10000 个候选名全被占用 ⇒ 返回 0");
    call.result = 0;
}

// ---------------------------------------------------------------------------------------
// 卷 / 盘
// ---------------------------------------------------------------------------------------
void shimGetVolumeInformationA(X86& cpu, ShimCall& call) {
    const char* api = "GetVolumeInformationA";
    requireMem(cpu, api);
    requireVfs(cpu, api);
    // 偏差 6：全是固定值
    shimLog("kernel32", api,
            "卷信息是固定值（卷名 \"AGE\"、序列号 0x%08X、文件系统 \"NTFS\"、大小写不敏感）",
            kFixedVolumeSerial);

    const std::uint32_t name_buf = call.u32(1);
    const std::uint32_t name_size = call.u32(2);
    if (name_buf != 0 && name_size != 0) {
        writeAnsiBuffer(cpu, name_buf, name_size, "AGE", api, "lpVolumeNameBuffer");
    }
    const std::uint32_t serial_ea = call.u32(3);
    if (serial_ea != 0) {
        requireCommitted(cpu, serial_ea, 4, api, "lpVolumeSerialNumber");
        cpu.mem->wr32(serial_ea, kFixedVolumeSerial);
    }
    const std::uint32_t max_comp_ea = call.u32(4);
    if (max_comp_ea != 0) {
        requireCommitted(cpu, max_comp_ea, 4, api, "lpMaximumComponentLength");
        cpu.mem->wr32(max_comp_ea, kMaxComponentLength);
    }
    const std::uint32_t flags_ea = call.u32(5);
    if (flags_ea != 0) {
        requireCommitted(cpu, flags_ea, 4, api, "lpFileSystemFlags");
        cpu.mem->wr32(flags_ea, kFileSystemFlags);
    }
    const std::uint32_t fs_buf = call.u32(6);
    const std::uint32_t fs_size = call.u32(7);
    if (fs_buf != 0 && fs_size != 0) {
        writeAnsiBuffer(cpu, fs_buf, fs_size, "NTFS", api, "lpFileSystemNameBuffer");
    }
    call.result = 1;
}

void shimGetDriveTypeA(X86& cpu, ShimCall& call) {
    requireVfs(cpu, "GetDriveTypeA");
    // 本模拟器只有一张盘：game_dir 所在的宿主盘；对 guest 一律回答"固定盘"
    call.result = 3u;  // DRIVE_FIXED
}

// guest 路径的首盘符 ⇒ GetLogicalDrives 的位（'A' ⇒ bit0）。不是盘符形态 ⇒ 0。
std::uint32_t guestDriveBit(const char* guest_path) {
    if (!guest_path || guest_path[0] == 0) return 0;
    unsigned char c = static_cast<unsigned char>(guest_path[0]);
    if (c >= 'a' && c <= 'z') c = static_cast<unsigned char>(c - 'a' + 'A');
    if (c < 'A' || c > 'Z') return 0;
    return 1u << static_cast<unsigned>(c - 'A');
}

void shimGetLogicalDrives(X86& cpu, ShimCall& call) {
    // 盘符表按 guest 自己用到的两个根推导（⛔ 不是宿主盘）：
    //   · AppData 的 guest 文本固定 `C:\Users\Amayui\...`（`runtime/vfs.h` 的唯一真源）
    //   · 游戏根缺省 `E:\Games\Eushully\天結`（guest 文本；`--game-dir` 只改宿主落点）
    std::uint32_t mask = guestDriveBit(lift::guestAppDataText());
    if (cpu.vfs) mask |= guestDriveBit(cpu.vfs->guestRoot().c_str());
    // 两个根都拿不到盘符（异常装配）⇒ 本安装实际只有 C: / E:（bit2 / bit4）。
    if (mask == 0) mask = (1u << 2) | (1u << 4);
    // 首调用留一条可回查记录（默认 warn 下不打印，`--log-level info` / `--log-cat file` 可查）。
    static bool logged = false;
    if (!logged) {
        logged = true;
        shimLogAt(LogLevel::Info, LogFile, "kernel32", "GetLogicalDrives",
                  "盘符 mask=0x%X（AppData=C:，游戏根=%s）", mask,
                  cpu.vfs ? cpu.vfs->guestRoot().c_str() : "(无 vfs)");
    }
    call.result = mask;
}

// ---------------------------------------------------------------------------------------
// GetFullPathNameA / GetSystemDirectoryA / GetWindowsDirectoryA
// ---------------------------------------------------------------------------------------
// ★ 固定的 **guest** 路径（⛔ 不是宿主路径：本模拟器不把宿主的 C:\WINDOWS 暴露给 guest）。
//   取值与本作年代一致（本模拟器报 XP 5.1.2600，系统盘是 C:）。
constexpr const char* kGuestWindowsDir = "C:\\WINDOWS";
constexpr const char* kGuestSystemDir = "C:\\WINDOWS\\SYSTEM32";

// 返回"所需大小（含结尾 0）"或"写入长度（不含结尾 0）"——文档的两种口径：
//   · 成功 ⇒ 长度，**不含**结尾 0；
//   · 缓冲太小（含 uSize==0 的"问大小"）⇒ 所需大小，**含**结尾 0。
void answerFixedDirectory(X86& cpu, ShimCall& call, const char* api, const char* guest_dir) {
    const std::uint32_t buf = call.u32(0);
    const std::uint32_t cap = call.u32(1);
    const std::string bytes = guest_dir;  // 全 ASCII ⇒ CP932 字节与 UTF-8 字节一致
    const std::uint32_t need = static_cast<std::uint32_t>(bytes.size()) + 1u;
    if (cap == 0) {  // "问大小"（允许 lpBuffer == NULL）
        call.result = need;
        return;
    }
    if (buf == 0) {
        cpu.shim.last_error = kErrInvalidParameter;
        shimLog("kernel32", api, "lpBuffer 为 NULL 但 uSize=%u ≠ 0 ⇒ 返回 0 + 错误 87", cap);
        call.result = 0;
        return;
    }
    if (cap < need) {
        call.result = need;  // 太小：返回所需大小（含结尾 0），不写缓冲
        return;
    }
    writeAnsiBuffer(cpu, buf, cap, bytes, api, "lpBuffer");
    call.result = static_cast<std::uint32_t>(bytes.size());
}

void shimGetSystemDirectoryA(X86& cpu, ShimCall& call) {
    requireMem(cpu, "GetSystemDirectoryA");
    answerFixedDirectory(cpu, call, "GetSystemDirectoryA", kGuestSystemDir);
}

void shimGetWindowsDirectoryA(X86& cpu, ShimCall& call) {
    requireMem(cpu, "GetWindowsDirectoryA");
    answerFixedDirectory(cpu, call, "GetWindowsDirectoryA", kGuestWindowsDir);
}

// ★ 文档（fileapi.h）：成功 ⇒ 长度**不含**结尾 0；缓冲太小 ⇒ 所需大小**含**结尾 0；
//   其它失败 ⇒ 0。相对路径相对当前目录（`SetCurrentDirectoryA` 的状态）；**不查文件是否存在**、
//   **不改调用方的大小写**（文档："GetFullPathName does not convert the specified file name"）。
//   ⇒ 规范化走 `Vfs::canonicalGuest`（纯文本；`..` 到根即止），⛔ 不走 `resolve()`（那会查宿主盘）。
void shimGetFullPathNameA(X86& cpu, ShimCall& call) {
    const char* api = "GetFullPathNameA";
    requireMem(cpu, api);
    requireVfs(cpu, api);
    const std::string guest_in = pathFromCp932(call.str(0), api);
    const std::uint32_t cap = call.u32(1);
    const std::uint32_t buf = call.u32(2);
    const std::uint32_t part_ptr = call.u32(3);
    if (guest_in.empty()) {
        cpu.shim.last_error = kErrInvalidParameter;
        shimLog("kernel32", api, "lpFileName 为 NULL / 空 ⇒ 返回 0 + 错误 87");
        call.result = 0;
        return;
    }
    const std::string full = cpu.vfs->canonicalGuest(guest_in);
    if (full.empty()) {
        cpu.shim.last_error = kErrInvalidParameter;
        shimLog("kernel32", api, "\"%s\" 规范化结果为空 ⇒ 返回 0 + 错误 87", guest_in.c_str());
        call.result = 0;
        return;
    }
    std::size_t bad = 0;
    const std::string bytes = utf8ToCp932(full, &bad);
    if (bad != 0) {
        shimLog("kernel32", api, "\"%s\" 里有 %u 个字符编不成 CP932（已写 '?'）", full.c_str(),
                static_cast<unsigned>(bad));
    }
    const std::uint32_t need = static_cast<std::uint32_t>(bytes.size()) + 1u;
    if (cap == 0) {  // "问大小"（允许 lpBuffer == NULL）
        call.result = need;
        return;
    }
    if (buf == 0) {
        cpu.shim.last_error = kErrInvalidParameter;
        shimLog("kernel32", api, "lpBuffer 为 NULL 但 nBufferLength=%u ≠ 0 ⇒ 返回 0 + 错误 87", cap);
        call.result = 0;
        return;
    }
    if (cap < need) {  // 太小：返回所需大小（含结尾 0），不写缓冲、不写 lpFilePart
        call.result = need;
        return;
    }
    writeAnsiBuffer(cpu, buf, cap, bytes, api, "lpBuffer");

    if (part_ptr != 0) {
        requireCommitted(cpu, part_ptr, 4, api, "lpFilePart");
        // 文档："If lpBuffer refers to a directory and not a file, lpFilePart receives zero."
        // ⇒ 调用方给的是目录形态（以分隔符结尾）或结果本身就是根 ⇒ 0；否则指向最后一个分量。
        const char last_in = guest_in.back();
        const bool dir_form = last_in == '\\' || last_in == '/' || full.back() == '\\';
        std::uint32_t part = 0;
        if (!dir_form) {
            const std::size_t slash = bytes.find_last_of("\\/");
            const std::size_t off = (slash == std::string::npos) ? 0u : slash + 1u;
            part = buf + static_cast<std::uint32_t>(off);
        }
        cpu.mem->wr32(part_ptr, part);
    }
    call.result = static_cast<std::uint32_t>(bytes.size());
}

// ---------------------------------------------------------------------------------------
// 文件时间
// ---------------------------------------------------------------------------------------
void shimGetFileTime(X86& cpu, ShimCall& call) {
    const char* api = "GetFileTime";
    requireHandles(cpu, api);
    FileState* st = fileOf(cpu, call.u32(0), api);
    if (!st) {
        call.result = 0;
        return;
    }
    const std::uint32_t creation_ea = call.u32(1);
    const std::uint32_t access_ea = call.u32(2);
    const std::uint32_t write_ea = call.u32(3);
    if (creation_ea != 0) requireCommitted(cpu, creation_ea, 8, api, "lpCreationTime");
    if (access_ea != 0) requireCommitted(cpu, access_ea, 8, api, "lpLastAccessTime");
    if (write_ea != 0) requireCommitted(cpu, write_ea, 8, api, "lpLastWriteTime");

    // 三个时间取宿主真值（SDL_GetPathInfo；见 vfs 的 hostFileTimes）。SDL 失败才退回 mtime 近似
    // （三值相同）——那是**退路**，不是默认口径。
    HostFileTimes times;
    if (!hostFileTimes(st->host_path, &times)) {
        std::error_code ec;
        const auto wt = fs::last_write_time(pathFromUtf8(st->host_path), ec);
        if (ec) {
            pathFailure(cpu, api, kErrFileNotFound, st->guest_path,
                        "[io] 宿主取文件时间失败：" + ec.message());
            call.result = 0;
            return;
        }
        const auto t = static_cast<std::uint64_t>(fileTime100ns(wt));
        times.create_100ns = t;
        times.access_100ns = t;
        times.write_100ns = t;
        shimLog("kernel32", api, "SDL_GetPathInfo 失败 ⇒ creation/access/write 退回宿主 mtime 近似");
    }
    const std::uint64_t values[3] = {times.create_100ns, times.access_100ns, times.write_100ns};
    const std::uint32_t slots[3] = {creation_ea, access_ea, write_ea};
    for (int i = 0; i < 3; ++i) {
        if (slots[i] == 0) continue;  // 三个出参都可为 NULL（真机允许）
        cpu.mem->wr32(slots[i], static_cast<std::uint32_t>(values[i] & 0xFFFFFFFFull));
        cpu.mem->wr32(slots[i] + 4u, static_cast<std::uint32_t>(values[i] >> 32));
    }
    call.result = 1;
}

// FILETIME 的"禁止后续更新"哨兵（两个 DWORD 全 0xFFFFFFFF）
constexpr std::uint64_t kFileTimeFreezeSentinel = 0xFFFFFFFFFFFFFFFFull;

// 读一个 FILETIME 出参（100 ns 自 1601）。返回 false = "这个时间不改"：
//   · 指针为 NULL（文档允许）；
//   · 两个 DWORD 全 0（文档："If the application does not need to change this information,
//     set this parameter either to NULL or to a pointer to a FILETIME ... set to 0"）；
//   · 两个 DWORD 全 0xFFFFFFFF（文档的"禁止后续更新"哨兵；宿主时间戳没有这个开关 ⇒ 记日志、不改）。
bool readOptionalFileTime(X86& cpu, std::uint32_t ea, const char* api, const char* what,
                          std::uint64_t* out) {
    if (ea == 0) return false;
    requireCommitted(cpu, ea, 8, api, what);
    const std::uint64_t v =
        static_cast<std::uint64_t>(cpu.mem->rd32(ea)) |
        (static_cast<std::uint64_t>(cpu.mem->rd32(ea + 4u)) << 32);
    if (v == 0) return false;
    if (v == kFileTimeFreezeSentinel) {
        shimLog("kernel32", api, "%s 是全 0xFFFFFFFF（禁止后续更新的哨兵）⇒ 本模拟器不改它", what);
        return false;
    }
    *out = v;
    return true;
}

// ★ 真写宿主时间戳（偏差 10）：Windows 三个都能写；POSIX 只有 access / write。
//   ⛔ 不"成功但什么都不做"：宿主侧失败 ⇒ FALSE + 真实错误码。
void shimSetFileTime(X86& cpu, ShimCall& call) {
    const char* api = "SetFileTime";
    requireHandles(cpu, api);
    FileState* st = fileOf(cpu, call.u32(0), api);
    if (!st) {
        call.result = 0;
        return;
    }
    std::uint64_t creation = 0;
    std::uint64_t access = 0;
    std::uint64_t write = 0;
    const bool has_creation = readOptionalFileTime(cpu, call.u32(1), api, "lpCreationTime", &creation);
    const bool has_access = readOptionalFileTime(cpu, call.u32(2), api, "lpLastAccessTime", &access);
    const bool has_write = readOptionalFileTime(cpu, call.u32(3), api, "lpLastWriteTime", &write);
    if (!has_creation && !has_access && !has_write) {
        // 文档：三个都可以不改（NULL / 全 0）⇒ 成功返回
        call.result = 1;
        return;
    }
    // ★ 写覆盖层（`--game-dir` 只读）：句柄指向安装树 ⇒ 这是**读打开**出来的句柄（写打开的
    //   目标已经在影子里，见 `createFile`）⇒ 不写宿主时间戳。⛔ 不改安装树（连元数据也不改）。
    if (cpu.vfs && cpu.vfs->writeOverlayEnabled() && cpu.vfs->isInstallTreePath(st->host_path)) {
        pathFailure(cpu, api, kErrAccessDenied, st->guest_path,
                    "[overlay] 安装树只读：这条句柄指向安装树（读打开），⛔ 不写时间戳");
        call.result = 0;
        return;
    }

#if defined(_WIN32)
    auto toFileTime = [](std::uint64_t v) {
        FILETIME ft;
        ft.dwLowDateTime = static_cast<DWORD>(v & 0xFFFFFFFFull);
        ft.dwHighDateTime = static_cast<DWORD>(v >> 32);
        return ft;
    };
    FILETIME ft_creation{};
    FILETIME ft_access{};
    FILETIME ft_write{};
    if (has_creation) ft_creation = toFileTime(creation);
    if (has_access) ft_access = toFileTime(access);
    if (has_write) ft_write = toFileTime(write);
    const fs::path p = pathFromUtf8(st->host_path);
    const std::wstring wpath = p.wstring();
    HANDLE h = ::CreateFileW(wpath.c_str(), FILE_WRITE_ATTRIBUTES,
                             FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                             OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        const DWORD e = ::GetLastError();
        cpu.shim.last_error = static_cast<std::uint32_t>(e);
        shimLog("kernel32", api, "\"%s\" 以 FILE_WRITE_ATTRIBUTES 打开失败（宿主错误 %lu）⇒ 返回 0",
                st->guest_path.c_str(), static_cast<unsigned long>(e));
        call.result = 0;
        return;
    }
    const BOOL ok = ::SetFileTime(h, has_creation ? &ft_creation : nullptr,
                                  has_access ? &ft_access : nullptr,
                                  has_write ? &ft_write : nullptr);
    const DWORD err = ok ? 0u : ::GetLastError();
    ::CloseHandle(h);
    if (!ok) {
        cpu.shim.last_error = static_cast<std::uint32_t>(err);
        shimLog("kernel32", api, "\"%s\" 的宿主 SetFileTime 失败（宿主错误 %lu）⇒ 返回 0",
                st->guest_path.c_str(), static_cast<unsigned long>(err));
        call.result = 0;
        return;
    }
#else
    // POSIX：`utimensat` 写 atime/mtime；macOS 额外用 `setattrlist(ATTR_CMN_CRTIME)` 写 birthtime。
    // 其它 POSIX / 文件系统不支持 birthtime ⇒ 只留一行日志（用户 2026-11-04 口径：能改就改，不能就算了）。
    const std::string& host = st->host_path;
    timespec ts[2];
    ts[0].tv_nsec = has_access ? 0 : UTIME_OMIT;
    ts[1].tv_nsec = has_write ? 0 : UTIME_OMIT;
    if (has_access) {
        const std::int64_t ns = static_cast<std::int64_t>((access - kFileTimeEpochDelta) * 100ull);
        ts[0].tv_sec = static_cast<time_t>(ns / 1000000000ll);
        ts[0].tv_nsec = static_cast<long>(ns % 1000000000ll);
    }
    if (has_write) {
        const std::int64_t ns = static_cast<std::int64_t>((write - kFileTimeEpochDelta) * 100ull);
        ts[1].tv_sec = static_cast<time_t>(ns / 1000000000ll);
        ts[1].tv_nsec = static_cast<long>(ns % 1000000000ll);
    }
    if ((has_access || has_write) && ::utimensat(AT_FDCWD, host.c_str(), ts, 0) != 0) {
        const int e = errno;
        cpu.shim.last_error = errnoToWin32(e);
        shimLog("kernel32", api, "\"%s\" 的 utimensat 失败（errno=%d %s）⇒ 返回 0",
                st->guest_path.c_str(), e, errnoText(e).c_str());
        call.result = 0;
        return;
    }
#if defined(__APPLE__)
    if (has_creation) {
        struct attrlist al{};
        al.bitmapcount = ATTR_BIT_MAP_COUNT;
        al.commonattr = ATTR_CMN_CRTIME;
        struct timespec birth{};
        const std::int64_t ns = static_cast<std::int64_t>((creation - kFileTimeEpochDelta) * 100ull);
        birth.tv_sec = static_cast<time_t>(ns / 1000000000ll);
        birth.tv_nsec = static_cast<long>(ns % 1000000000ll);
        if (::setattrlist(host.c_str(), &al, &birth, sizeof(birth), 0) != 0) {
            const int e = errno;
            // 不是失败路径：atime/mtime 已经写成功，creation 是"能改就改"的额外项。
            shimLog("kernel32", api,
                    "\"%s\" 的 creation time 写入失败（setattrlist errno=%d %s）⇒ 跳过，其余时间已写",
                    st->guest_path.c_str(), e, errnoText(e).c_str());
        }
    }
#else
    if (has_creation) {
        shimLog("kernel32", api,
                "\"%s\" 的 creation time 在 POSIX 上不可移植 ⇒ 未写入（文档允许文件系统不记录它）",
                st->guest_path.c_str());
    }
#endif
#endif
    call.result = 1;
}

// ---------------------------------------------------------------------------------------
// FindFirstFileA / FindNextFileA / FindClose
// ---------------------------------------------------------------------------------------
// ★ CP932 的安全截断只有一份实现（`runtime/cp932` 的 `cp932Truncate`）：`cFileName` 定长 260 字节，
//   截断时必须成对丢双字节字符（⛔ 不留半个字符）。

void fillFindData(X86& cpu, std::uint32_t ea, const HostDirEntry& e, const char* api) {
    requireCommitted(cpu, ea, kFindDataSize, api, "lpFindFileData");
    cpu.mem->fillBytes(ea, 0, kFindDataSize);
    cpu.mem->wr32(ea + kFdAttributes, e.attributes);
    // 三个时间各写各的（宿主真值；见 vfs 的 hostFileTimes）
    const std::uint64_t times[3] = {e.create_time_100ns, e.access_time_100ns, e.write_time_100ns};
    const std::uint32_t offs[3] = {kFdCreationTime, kFdLastAccessTime, kFdLastWriteTime};
    for (int i = 0; i < 3; ++i) {
        cpu.mem->wr32(ea + offs[i], static_cast<std::uint32_t>(times[i] & 0xFFFFFFFFull));
        cpu.mem->wr32(ea + offs[i] + 4u, static_cast<std::uint32_t>(times[i] >> 32));
    }
    cpu.mem->wr32(ea + kFdSizeHigh, static_cast<std::uint32_t>(e.size >> 32));
    cpu.mem->wr32(ea + kFdSizeLow, static_cast<std::uint32_t>(e.size & 0xFFFFFFFFull));
    cpu.mem->wr32(ea + kFdReserved0, 0u);
    cpu.mem->wr32(ea + kFdReserved1, 0u);

    std::size_t bad = 0;
    const std::string bytes = utf8ToCp932(e.name, &bad);
    if (bad != 0) {
        shimLog("kernel32", api, "文件名 \"%s\" 里有 %u 个字符不能编成 CP932（已写 '?'）",
                e.name.c_str(), static_cast<unsigned>(bad));
    }
    const std::string clipped = cp932Truncate(bytes, kFdFileNameChars - 1u);
    if (clipped.size() != bytes.size()) {
        shimLog("kernel32", api, "文件名 \"%s\" 超过 %u 字节 ⇒ 截断到 \"%s\"", e.name.c_str(),
                static_cast<unsigned>(kFdFileNameChars - 1u), clipped.c_str());
    }
    if (!clipped.empty()) cpu.mem->writeBytes(ea + kFdFileName, clipped.data(), clipped.size());
    // cAlternateFileName 保持 0（偏差 9：8.3 短名不模拟；plan §9 R2）
}

void shimFindFirstFileA(X86& cpu, ShimCall& call) {
    const char* api = "FindFirstFileA";
    requireHandles(cpu, api);
    requireVfs(cpu, api);
    const std::string guest = pathFromCp932(call.str(0), api);
    const std::uint32_t data_ea = call.u32(1);
    requireCommitted(cpu, data_ea, kFindDataSize, api, "lpFindFileData");

    std::vector<HostDirEntry> entries;
    std::string why;
    if (!cpu.vfs->find(guest, &entries, &why)) {
        pathFailure(cpu, api, vfsErrorToWin32(why), guest, why, LogLevel::Debug);
        call.result = kInvalidHandleValue;
        return;
    }
    if (entries.empty()) {
        pathFailure(cpu, api, kErrFileNotFound, guest, "[notfound] 没有匹配的条目", LogLevel::Debug);
        call.result = kInvalidHandleValue;
        return;
    }
    // 时间戳来源：每次 FindFirst 留一行（plan 的"不许静默"；见文件头偏差 9）
    shimLog("kernel32", api,
            "枚举顺序 = Vfs::find 排序后的顺序（%u 条）；时间戳走 hostFileTimes（SDL 真值，失败才回退 mtime）",
            static_cast<unsigned>(entries.size()));

    auto* fs_state = new FindState{};
    fs_state->entries = std::move(entries);
    fs_state->cursor = 0;
    const std::uint32_t h = cpu.handles->add(HandleKind::Find, guest.c_str(), fs_state);
    HandleEntry* entry = cpu.handles->get(h);
    if (!entry) {
        delete fs_state;
        shimAbort("kernel32", api, "句柄表拒绝分配查找句柄（add 后立刻取不到 0x%08X）", h);
    }
    entry->destroy = &destroyFind;
    fillFindData(cpu, data_ea, fs_state->entries[0], api);
    fs_state->cursor = 1;
    call.result = h;
}

void shimFindNextFileA(X86& cpu, ShimCall& call) {
    const char* api = "FindNextFileA";
    requireHandles(cpu, api);
    FindState* fs_state = findOf(cpu, call.u32(0), api);
    if (!fs_state) {
        call.result = 0;
        return;
    }
    const std::uint32_t data_ea = call.u32(1);
    requireCommitted(cpu, data_ea, kFindDataSize, api, "lpFindFileData");
    if (fs_state->cursor >= fs_state->entries.size()) {
        cpu.shim.last_error = kErrNoMoreFiles;  // ERROR_NO_MORE_FILES(18)
        call.result = 0;
        return;
    }
    fillFindData(cpu, data_ea, fs_state->entries[fs_state->cursor], api);
    ++fs_state->cursor;
    call.result = 1;
}

void shimFindClose(X86& cpu, ShimCall& call) {
    const char* api = "FindClose";
    requireHandles(cpu, api);
    const std::uint32_t h = call.u32(0);
    HandleEntry* e = cpu.handles->get(h);
    if (!e || !e->used) cpu.handles->invalidHandle(h, api);
    if (e->kind != HandleKind::Find) {
        cpu.shim.last_error = kErrInvalidHandle;
        shimLog("kernel32", api, "句柄 0x%08X 不是查找句柄（kind=%s）⇒ 返回 FALSE", h,
                handleKindName(e->kind));
        call.result = 0;
        return;
    }
    // ★ 与 CloseHandle 同一个回收点（`DuplicateHandle` 可能还有别的句柄指着这个 FindState）
    releasePayload(*cpu.handles, h);
    if (!cpu.handles->close(h)) {
        cpu.shim.last_error = kErrInvalidHandle;
        shimLog("kernel32", api, "句柄表拒绝关闭 0x%08X ⇒ 返回 FALSE", h);
        call.result = 0;
        return;
    }
    call.result = 1;
}

}  // namespace

// ★ 诊断（`LIFT_VFS_TIMING=1`）：帧边界（`kernel32_file.h` 的声明；宿主帧循环每帧调一次）。
//   必须在匿名命名空间**外面**定义 —— 否则是内部链接，AOT 臂（另一个 TU）链接不到。
void vfsTimingFrameBoundary(std::uint64_t frame) { vfstime::frameBoundary(frame); }

// ★ 同上：`frame_watch` 的判据之一（缺了它，`LIFT_VFS_TIMING` 在帧体里静默失效）。
bool vfsTimingOn() { return vfstime::on(); }

std::FILE* liftFileStream(X86& cpu, std::uint32_t handle) {
    if (!cpu.handles) return nullptr;
    HandleEntry* e = cpu.handles->get(handle);
    if (!e || !e->used || e->kind != HandleKind::File || !e->payload) return nullptr;
    FileState* st = static_cast<FileState*>(e->payload);
    if (st->fp == nullptr && st->cached != nullptr) {
        // ★ C7：内容缓存的句柄 + mmio（`mmioOpenA` 沿同一个 `FILE*` 读 RIFF）⇒ **按需**开一份
        //   只读宿主流，并把游标对齐到缓存游标；此后这个句柄**回到 `FILE*` 语义**
        //   （ReadFile / 定位都走 `fp`，与改动前逐位相同）。
        //   为什么不是"让 mmio 读缓存"：mmio 的合同就是"沿 guest 文件句柄的同一个 `FILE*`"，
        //   换一套接口等于给 mmio 加第二个实现 —— 而这条路径只发生在"句柄被 mmio 拿去"时
        //   （音频 wav 头解析），一次 open 的代价可以接受。
        st->fp = openHostFile(st->host_path, "rb");
        if (st->fp != nullptr && st->cached_pos != 0) {
            (void)seekFile64(st->fp, static_cast<std::int64_t>(st->cached_pos), SEEK_SET);
        }
        if (st->fp == nullptr) return nullptr;
    }
    return st->fp;
}

// =======================================================================================
// 注册（唯一导出，见 register.h）
// =======================================================================================
void registerFileShims(ShimRegistry& s) {
    // ---- 打开 / 读写 / 定位 ----
    s.add("kernel32", "CreateFileA", Conv::Stdcall, 7, shimCreateFileA);
    s.add("kernel32", "CreateFileW", Conv::Stdcall, 7, shimCreateFileW);
    s.add("kernel32", "ReadFile", Conv::Stdcall, 5, readFile);
    s.add("kernel32", "WriteFile", Conv::Stdcall, 5, writeFile);
    s.add("kernel32", "FlushFileBuffers", Conv::Stdcall, 1, shimFlushFileBuffers);
    s.add("kernel32", "SetFilePointer", Conv::Stdcall, 4, shimSetFilePointer);
    // ★ argc=5（偏差 1：LARGE_INTEGER 占两个栈槽，真机是 SetFilePointerEx@20）
    s.add("kernel32", "SetFilePointerEx", Conv::Stdcall, 5, shimSetFilePointerEx);
    s.add("kernel32", "GetFileSize", Conv::Stdcall, 2, shimGetFileSize);

    // ---- 属性 / 删除 / 改名 / 复制 / 目录 ----
    s.add("kernel32", "GetFileAttributesA", Conv::Stdcall, 1, shimGetFileAttributesA);
    s.add("kernel32", "SetFileAttributesA", Conv::Stdcall, 2, shimSetFileAttributesA);
    s.add("kernel32", "DeleteFileA", Conv::Stdcall, 1, shimDeleteFileA);
    s.add("kernel32", "MoveFileA", Conv::Stdcall, 2, shimMoveFileA);
    s.add("kernel32", "CopyFileA", Conv::Stdcall, 3, shimCopyFileA);
    s.add("kernel32", "CreateDirectoryA", Conv::Stdcall, 2, shimCreateDirectoryA);
    s.add("kernel32", "RemoveDirectoryA", Conv::Stdcall, 1, shimRemoveDirectoryA);

    // ---- 当前目录 ----
    s.add("kernel32", "GetCurrentDirectoryA", Conv::Stdcall, 2, shimGetCurrentDirectoryA);
    s.add("kernel32", "GetCurrentDirectoryW", Conv::Stdcall, 2, shimGetCurrentDirectoryW);
    s.add("kernel32", "SetCurrentDirectoryA", Conv::Stdcall, 1, shimSetCurrentDirectoryA);

    // ---- 枚举 ----
    s.add("kernel32", "FindFirstFileA", Conv::Stdcall, 2, shimFindFirstFileA);
    s.add("kernel32", "FindNextFileA", Conv::Stdcall, 2, shimFindNextFileA);
    s.add("kernel32", "FindClose", Conv::Stdcall, 1, shimFindClose);

    // ---- 临时目录 / 临时文件 / 卷 / 盘 ----
    s.add("kernel32", "GetTempPathA", Conv::Stdcall, 2, shimGetTempPathA);
    s.add("kernel32", "GetTempFileNameA", Conv::Stdcall, 4, shimGetTempFileNameA);
    s.add("kernel32", "GetVolumeInformationA", Conv::Stdcall, 8, shimGetVolumeInformationA);
    s.add("kernel32", "GetDriveTypeA", Conv::Stdcall, 1, shimGetDriveTypeA);
    s.add("kernel32", "GetLogicalDrives", Conv::Stdcall, 0, shimGetLogicalDrives);

    // ---- 文件时间（读：近似；写：真写宿主时间戳，见偏差 10）----
    s.add("kernel32", "GetFileTime", Conv::Stdcall, 4, shimGetFileTime);
    s.add("kernel32", "SetFileTime", Conv::Stdcall, 4, shimSetFileTime);

    // ---- 路径规范化 / 固定目录（⛔ 固定 guest 路径，不暴露宿主路径）----
    s.add("kernel32", "GetFullPathNameA", Conv::Stdcall, 4, shimGetFullPathNameA);
    s.add("kernel32", "GetSystemDirectoryA", Conv::Stdcall, 2, shimGetSystemDirectoryA);
    s.add("kernel32", "GetWindowsDirectoryA", Conv::Stdcall, 2, shimGetWindowsDirectoryA);
}

}  // namespace lift
