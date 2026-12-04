// emulator-lift · 文件与路径族（pure：在 $env:TEMP 下自建目录，不碰游戏 / LFS / `--game-dir`）
//
// 判据（plan §6 S6 / §9 R2）：
// ① `CreateFileA` / `WriteFile` / `CloseHandle` 之后，**宿主盘上**真的出现了那个文件，且内容逐字节相同；
// ② 大小写不敏感路径解析：`SUB\A.TXT` 命中宿主上的 `sub/a.txt`，内容逐字节读回（含 `SetFilePointer`
//    之后的位置语义、EOF 的"TRUE + 0 字节"）；
// ③ `GetFileSize` 的高低 32 位、`FindFirstFileA` / `FindNextFileA` 的名字与大小、
//    枚举结束码 `ERROR_NO_MORE_FILES(18)`、`FindClose` 回收；
// ④ 属性（文件 = ARCHIVE、目录 = DIRECTORY）、`GetCurrentDirectoryA` 的"缺省 = guestRoot"、
//    `SetCurrentDirectoryA("sub")` 之后相对路径确实落在 `sub` 下；
// ⑤ 越界：`..\..\escape.txt` ⇒ `INVALID_HANDLE_VALUE` + 非 0 错误码，且**宿主上任何地方都没有**
//    那个文件（⛔ 也没"夹回根里"）；
// ⑥ 删除后 `GetFileAttributesA` 走真实失败码 2。
//
// ★ 为什么每条断言都要看宿主盘：本族最坏的失败形态是"guest 以为成功了、盘上什么都没有"
//   （见 overrides.md 的"⛔ 没有静默 no-op 这一档"）⇒ 只断言返回值等于 1 是不够的。
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif

#include "check.h"
#include "interp/machine.h"
#include "win32-shim/register.h"

// 父代理在 `shims/register.h` 里补 `void registerFileShims(ShimRegistry&)` 的声明；
// 这里再声明一次，让本夹具**不依赖**那次改动（C++ 允许重复的相同声明）。
namespace lift {
void registerFileShims(ShimRegistry& shims);
}

namespace {

namespace fs = std::filesystem;

constexpr std::uint32_t kCodeEa = 0x00401000u;
constexpr std::uint32_t kDataEa = 0x00402000u;
constexpr std::uint32_t kStubEa = 0x7FFE0200u;  // 文件族的桩地址从 0x7FFE0200 起（4 字节步进）

constexpr std::uint32_t kInvalidHandleValue = 0xFFFFFFFFu;

// Win32 常量（与 kernel32_file.cpp 的同一个名字对应）
constexpr std::uint32_t kGenericRead = 0x80000000u;
constexpr std::uint32_t kGenericWrite = 0x40000000u;
constexpr std::uint32_t kGenericAll = 0x10000000u;
constexpr std::uint32_t kFileReadData = 0x00000001u;
constexpr std::uint32_t kFileWriteData = 0x00000002u;
constexpr std::uint32_t kShareRead = 0x00000001u;   // FILE_SHARE_READ
constexpr std::uint32_t kShareWrite = 0x00000002u;  // FILE_SHARE_WRITE
constexpr std::uint32_t kCreateNew = 1u;
constexpr std::uint32_t kCreateAlways = 2u;
constexpr std::uint32_t kOpenExisting = 3u;
constexpr std::uint32_t kOpenAlways = 4u;
constexpr std::uint32_t kTruncateExisting = 5u;
constexpr std::uint32_t kAttrDirectory = 0x00000010u;
constexpr std::uint32_t kAttrArchive = 0x00000020u;

// dwMoveMethod
constexpr std::uint32_t kFileBegin = 0u;
constexpr std::uint32_t kFileCurrent = 1u;
constexpr std::uint32_t kFileEnd = 2u;

// 错误码（S6-1 / S6-2 / S6-6 的断言用）
constexpr std::uint32_t kErrAccessDenied = 5u;
constexpr std::uint32_t kErrInvalidHandle = 6u;
constexpr std::uint32_t kErrSharingViolation = 32u;
constexpr std::uint32_t kErrFileExists = 80u;
constexpr std::uint32_t kErrInvalidParameter = 87u;
constexpr std::uint32_t kErrNegativeSeek = 131u;
constexpr std::uint32_t kErrAlreadyExists = 183u;
// winmm 的 MMIO 错误码（`mmsystem.h`：MMIOERR_BASE(256) + 16）
constexpr std::uint32_t kMmioErrInvalidFileHandle = 272u;

// 标准句柄三元组（GetFileType / GetConsoleMode / SetStdHandle）
constexpr std::uint32_t kFileTypeDisk = 1u;     // FILE_TYPE_DISK
constexpr std::uint32_t kFileTypeChar = 2u;     // FILE_TYPE_CHAR
constexpr std::uint32_t kStdInput = 0xFFFFFFF6u;   // (DWORD)-10
constexpr std::uint32_t kStdOutput = 0xFFFFFFF5u;  // (DWORD)-11
constexpr std::uint32_t kStdError = 0xFFFFFFF4u;   // (DWORD)-12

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
constexpr std::uint32_t kFdAltName = 0x130u;

// 1601-01-01 → 1970-01-01 的 100 ns 数（与 kernel32_file.cpp:152 同一个常数）
constexpr std::uint64_t kFileTimeEpochDelta = 116444736000000000ull;

std::uint32_t processId() {
#if defined(_WIN32)
    return static_cast<std::uint32_t>(::_getpid());
#else
    return static_cast<std::uint32_t>(::getpid());
#endif
}

std::string pathToUtf8(const fs::path& p) {
    const std::u8string u = p.u8string();
    return std::string(reinterpret_cast<const char*>(u.data()), u.size());
}

// 反向：UTF-8 文本 → fs path（宿主路径一律 UTF-8 ⇒ ⛔ 不走 `fs::path(const std::string&)`
// 那条按 ANSI 代码页解释的窄构造）
fs::path pathFromUtf8(const std::string& s) {
    const std::u8string u(reinterpret_cast<const char8_t*>(s.data()), s.size());
    return fs::path(u);
}

// 直接读宿主文件（判据要求"逐字节相等"，⛔ 不读 guest 里的副本自证）
std::string readHostFile(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    if (!in) return std::string("<打不开>");
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

// 直接写宿主文件（**守卫自造安装树**用：模拟"安装树里那份只读字节"；⛔ 不是产品路径）
void writeHostFile(const fs::path& p, const std::string& bytes) {
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
}

// 宿主目录的条目数（⑮ 的"索引真的把整个目录记下来了吗"用它，⛔ 不写死数字）。
std::size_t countHostEntries(const fs::path& dir) {
    std::error_code e;
    std::size_t n = 0;
    for (fs::directory_iterator it(dir, e), end; it != end; it.increment(e)) ++n;
    return n;
}

// ★ ⑮ / ⑯ 共用的探针表：解析语义的边角一次列全 —— 精确 / ASCII 大小写变体 / 非 ASCII（精确与
//   变体）/ **中间段是文件** / 最后一段缺失 / 中间目录缺失 / 最后一段是目录 / `..` 越界。
//   路径都相对 guest 根 `C:\lift-game`（夹具的 guestRoot），宿主落点 = `<tmp>/pidx`。
struct PathProbe {
    const char* guest;
    const char* label;
};
const PathProbe kPathProbes[] = {
    {"C:\\lift-game\\pidx\\sub\\blob.bin", "精确（嵌套存在）"},
    {"C:\\lift-game\\pidx\\SUB\\BLOB.BIN", "ASCII 大小写变体"},
    {"C:\\lift-game\\pidx\\MixedCase.TXT", "混合大小写精确"},
    {"C:\\lift-game\\pidx\\mixedcase.txt", "混合大小写变体"},
    {"C:\\lift-game\\pidx\\日本語.dat", "非 ASCII 精确"},
    {"C:\\lift-game\\pidx\\日本語.DAT", "非 ASCII 大小写变体（按宿主语义，两档必须一致）"},
    {"C:\\lift-game\\pidx\\file_as_dir\\x.txt", "中间段是文件（下一段 ASCII）"},
    {"C:\\lift-game\\pidx\\file_as_dir\\日本語", "中间段是文件（下一段非 ASCII ⇒ 分支不同）"},
    {"C:\\lift-game\\pidx\\sub\\nope.bin", "最后一段缺失"},
    {"C:\\lift-game\\pidx\\nope\\deep.txt", "中间目录缺失"},
    {"C:\\lift-game\\pidx\\sub", "最后一段是目录"},
    {"C:\\lift-game\\..\\..\\escape.txt", "`..` 越界"},
};

// 造 ⑮ / ⑯ 的安装树（宿主侧直接写 = "只读来源"；⛔ 不经过产品写路径）。
void makePathProbeTree(const fs::path& tmp) {
    std::error_code e;
    const fs::path pidx = tmp / "pidx";
    fs::create_directories(pidx / "sub", e);
    std::string payload;
    payload.reserve(256);
    for (int i = 0; i < 256; ++i) payload.push_back(static_cast<char>(i));
    writeHostFile(pidx / "sub" / "blob.bin", payload);
    writeHostFile(pidx / "MixedCase.TXT", "MIXED");
    // ★ 非 ASCII 名字必须自己从 **UTF-8 文本**转 `fs::path`（`path("日本語.dat")` 那条窄构造按
    //   ANSI 代码页解释，CP932 下会抛 / 变成乱码 —— 本仓的宿主路径一律 UTF-8）。
    writeHostFile(pidx / pathFromUtf8("日本語.dat"), "JP");
    // ★ "中间段是文件"的探针（⛔ 不是目录）：现有实现在**下一段**上按 `[notdir]` / `[notfound]`
    //   分岔，索引必须复现**同一支**（这一条是最容易写错的地方）。
    writeHostFile(pidx / "file_as_dir", "I-AM-A-FILE");
}

// 读 guest 里的 FILETIME（lo, hi 两个 DWORD）
std::uint64_t readFileTime(lift::Machine& m, std::uint32_t ea) {
    return static_cast<std::uint64_t>(m.mem().rd32(ea)) |
           (static_cast<std::uint64_t>(m.mem().rd32(ea + 4u)) << 32);
}

// 最小机器码装配器（照 tests/strfmt.cpp）
struct Asm {
    std::vector<std::uint8_t> b;
    std::uint32_t currentEa() const { return kCodeEa + static_cast<std::uint32_t>(b.size()); }
    void u8(std::uint8_t v) { b.push_back(v); }
    void u32(std::uint32_t v) {
        for (int i = 0; i < 4; ++i) b.push_back(static_cast<std::uint8_t>((v >> (8 * i)) & 0xFFu));
    }
    void pushImm(std::uint32_t v) {
        u8(0x68);
        u32(v);
    }
    void callRel(std::uint32_t target) {
        const auto at = static_cast<std::int32_t>(currentEa());
        const auto rel = static_cast<std::int32_t>(target) - (at + 5);
        u8(0xE8);
        u32(static_cast<std::uint32_t>(rel));
    }
    void ret() { u8(0xC3); }
};

struct Stub {
    std::string name;
    std::uint32_t ea = 0;
    std::uint32_t id = 0;
};

struct Fixture {
    lift::Machine m;
    std::string err;
    std::uint32_t data_cursor = kDataEa;
    bool ok = true;
    std::vector<Stub> stubs;

    explicit Fixture(const std::string& game_dir) {
        ok = m.initBare(&err) && m.prepareStack(&err);
        if (!ok) return;
        lift::registerFileShims(m.shims());
        lift::registerSyncShims(m.shims());  // CloseHandle（文件句柄由它调 destroy 回收）
        // ★ 标准句柄三元组（GetStdHandle / SetStdHandle / GetFileType / GetConsoleMode）在
        //   bootstrap 那一族里注册（REQ-01M6K69K9HM3ETCDNMJWPHGXJC 的新用例要用）
        lift::registerBootstrapShims(m.shims());
        // mmio：沿 guest 文件句柄的同一个 `FILE*` 读（winmm_audio.cpp）；用例见 `mmio-...`
        lift::registerWinmmAudioShims(m.shims());

        const char* const names[] = {
            "CreateFileA",     "ReadFile",          "WriteFile",        "SetFilePointer",
            "SetFilePointerEx", "GetFileSize",      "CloseHandle",      "FindFirstFileA",
            "FindNextFileA",   "FindClose",         "CreateDirectoryA", "DeleteFileA",
            "GetFileAttributesA", "GetCurrentDirectoryA", "SetCurrentDirectoryA",
            "GetFileTime",     "SetFileTime",
            "GetStdHandle",    "SetStdHandle",      "GetFileType",      "GetConsoleMode",
        };
        std::uint32_t ea = kStubEa;
        for (const char* name : names) {
            lift::ShimDef* def = m.shims().findMutable("kernel32", name);
            if (!def) {
                ok = false;
                err = std::string("shim 没注册：kernel32!") + name;
                return;
            }
            def->stub_ea = ea;
            stubs.push_back(Stub{name, ea, def->id});
            ea += 4u;
        }
        // winmm 的 mmio 组（同一张桩表；`call()` 只按名字取地址）
        for (const char* name : {"mmioOpenA", "mmioRead", "mmioClose", "mmioAscend"}) {
            lift::ShimDef* def = m.shims().findMutable("winmm", name);
            if (!def) {
                ok = false;
                err = std::string("shim 没注册：winmm!") + name;
                return;
            }
            def->stub_ea = ea;
            stubs.push_back(Stub{name, ea, def->id});
            ea += 4u;
        }
        m.vfs().setGameDir(game_dir);
        // ★ 用 ASCII 的 guest 根：A 版返回的是 **CP932 字节**，而 std::string 的期望值是 UTF-8 ——
        //   日文根会让"编码正确"看起来像"路径错误"。CP932 的编解码本身由 strfmt 夹具守。
        m.vfs().setGuestRoot("C:\\lift-game");
        m.vfs().setGuestCwd("C:\\lift-game");
        for (const Stub& s : stubs) m.cache().installShim(s.ea, s.id);
    }

    std::uint32_t stubEa(const std::string& name) const {
        for (const Stub& s : stubs) {
            if (s.name == name) return s.ea;
        }
        return 0;
    }

    std::uint32_t put(const void* p, std::size_t n) {
        const std::uint32_t ea = data_cursor;
        data_cursor = (data_cursor + static_cast<std::uint32_t>(n) + 15u) & ~15u;
        ok = ok && m.placeData(ea, p, n, &err);
        return ea;
    }
    std::uint32_t cstr(const std::string& s) { return put(s.c_str(), s.size() + 1); }
    std::uint32_t zeroBuf(std::size_t n = 512) {
        std::vector<std::uint8_t> z(n, 0);
        return put(z.data(), z.size());
    }

    // 一次 guest 调用：push（逆序）+ call + ret。
    // ★ stdcall：被调方在 dispatcher 里已经弹过 `argc*4` 字节 ⇒ 这里**只** `ret`
    //   （再 `add esp` 会多弹一次，`ret` 就吃到栈外的垃圾 —— 见 tests/strfmt.cpp 的 cdecl 版差异）。
    std::uint32_t call(const std::string& shim, const std::vector<std::uint32_t>& args) {
        if (!ok) return 0;
        const std::uint32_t target = stubEa(shim);
        if (target == 0) {
            lift_test::failf(__FILE__, __LINE__, "shim \"%s\" 在本夹具里没有桩地址", shim.c_str());
            return 0;
        }
        // ★ 每次调用都清块缓存：不同实参个数会生成不同的机器码，同一个 EA 不能复用旧块。
        //   `clear()` 会连 shim 块一起清掉 ⇒ 清完再把它们装回去。
        m.cache().clear();
        for (const Stub& s : stubs) m.cache().installShim(s.ea, s.id);
        // ★ 复位栈到哨兵：上一次 `ret` 之后 esp 已经抬过 4 字节，不复位会覆盖 0xFFFFFFFF 哨兵。
        m.cpu().esp() = m.layout().stack_top - 4u;
        m.mem().wr32(m.cpu().esp(), 0xFFFFFFFFu);

        Asm a;
        for (auto it = args.rbegin(); it != args.rend(); ++it) a.pushImm(*it);
        a.callRel(target);
        a.ret();
        ok = ok && m.placeCode(kCodeEa, a.b.data(), a.b.size(), &err);
        m.cpu().eip = kCodeEa;
        if (!ok) return 0;

        lift::RunOptions o;
        o.until_ea = 0xFFFFFFFFu;
        o.max_insns = 10000;
        const lift::RunResult r = m.run(o);
        LIFT_CHECK(r.reason == lift::StopReason::UntilEa);
        return m.cpu().eax();
    }
};

}  // namespace

int main() {
    using namespace lift_test;

    // ---------------- 唯一临时目录：$env:TEMP\lift-file-io-<pid>（结束时删掉）----------------
    std::error_code ec;
    const fs::path tmp =
        fs::temp_directory_path(ec) / ("lift-file-io-" + std::to_string(processId()));
    if (ec) {
        std::fprintf(stderr, "[file-io] 取宿主临时目录失败：%s\n", ec.message().c_str());
        return 1;
    }
    fs::remove_all(tmp, ec);
    ec.clear();
    if (!fs::create_directories(tmp, ec) || ec) {
        std::fprintf(stderr, "[file-io] 建临时目录 \"%s\" 失败：%s\n", pathToUtf8(tmp).c_str(),
                     ec.message().c_str());
        return 1;
    }
    struct Cleanup {
        fs::path p;
        ~Cleanup() {
            std::error_code e;
            fs::remove_all(p, e);
        }
    } cleanup{tmp};
    const std::string game = pathToUtf8(tmp);  // 宿主 game_dir（UTF-8）——本族的"唯一根"

    Fixture f(game);
    LIFT_CHECK(f.ok);
    if (!f.ok) {
        std::fprintf(stderr, "[file-io] 夹具构造失败：%s\n", f.err.c_str());
        return finish("file-io");
    }

    // ---------------- ① CreateDirectoryA + CreateFileA(CREATE_ALWAYS) + WriteFile + CloseHandle ----------------
    {
        g_current_case = "create-write-close";
        const std::uint32_t p_sub = f.cstr("sub");
        LIFT_CHECK_EQ_U32(f.call("CreateDirectoryA", {p_sub, 0u}), 1u);
        LIFT_CHECK(fs::is_directory(tmp / "sub"));  // 宿主盘上真的建出来了

        const std::uint32_t p_file = f.cstr("sub\\a.txt");
        const std::uint32_t h =
            f.call("CreateFileA", {p_file, kGenericWrite, 0u, 0u, kCreateAlways, 0x80u, 0u});
        LIFT_CHECK_NE_U32(h, kInvalidHandleValue);
        LIFT_CHECK(fs::exists(tmp / "sub" / "a.txt"));  // 宿主盘上真的出现了

        const std::uint32_t data = f.cstr("hello");
        const std::uint32_t nwritten = f.zeroBuf(4);
        LIFT_CHECK_EQ_U32(f.call("WriteFile", {h, data, 5u, nwritten, 0u}), 1u);
        LIFT_CHECK_EQ_U32(f.m.mem().rd32(nwritten), 5u);
        LIFT_CHECK_EQ_U32(f.call("CloseHandle", {h}), 1u);

        std::error_code size_ec;
        const auto host_size = fs::file_size(tmp / "sub" / "a.txt", size_ec);
        LIFT_CHECK(!size_ec && host_size == 5u);
        LIFT_CHECK(readHostFile(tmp / "sub" / "a.txt") == "hello");  // 逐字节
        std::printf("[case] create-write-close: CreateDirectoryA(\"sub\") 建出宿主目录；"
                    "CreateFileA(\"sub\\\\a.txt\", GENERIC_WRITE, CREATE_ALWAYS) ⇒ 句柄 0x%08X；"
                    "WriteFile 写 5 字节；CloseHandle 后宿主文件恰好是 \"hello\"\n",
                    h);
    }

    // ---------------- ①b mmio：坏 HMMIO 的真实错误码 + 有效路径不回归 ----------------
    //   `mmioAscend` / `mmioClose` 坏句柄 ⇒ MMIOERR_INVALIDFILEHANDLE(272)（修前为 0 = 成功）；
    //   `mmioRead` 坏句柄仍是 0 字节（文档失败值），只是补一条 Debug。
    {
        g_current_case = "mmio-bad-handle-and-valid";
        const std::uint32_t p_file = f.cstr("mmio.bin");
        const std::uint32_t h =
            f.call("CreateFileA", {p_file, kGenericWrite, 0u, 0u, kCreateAlways, 0x80u, 0u});
        LIFT_CHECK_NE_U32(h, kInvalidHandleValue);
        const std::uint32_t payload = f.cstr("RIFF");
        const std::uint32_t written = f.zeroBuf(4);
        LIFT_CHECK_EQ_U32(f.call("WriteFile", {h, payload, 4u, written, 0u}), 1u);
        LIFT_CHECK_EQ_U32(f.call("SetFilePointer", {h, 0u, 0u, kFileBegin}), 0u);

        // MMIOINFO：76 字节，adwInfo[0]（+48）= guest 文件句柄（mmioOpenA 的约定）
        const std::uint32_t info = f.zeroBuf(76);
        f.m.mem().wr32(info + 48u, h);
        const std::uint32_t hmmio = f.call("mmioOpenA", {0u, info, 0u});
        LIFT_CHECK_NE_U32(hmmio, 0u);
        const std::uint32_t buf = f.zeroBuf(8);
        LIFT_CHECK_EQ_U32(f.call("mmioRead", {hmmio, buf, 4u}), 4u);
        LIFT_CHECK(f.m.mem().readCString(buf) == "RIFF");
        LIFT_CHECK_EQ_U32(f.call("mmioClose", {hmmio, 0u}), 0u);  // 有效句柄照旧成功

        const std::uint32_t lpck = f.zeroBuf(20);
        const std::uint32_t bad = 0xDEADBEEFu;
        LIFT_CHECK_EQ_U32(f.call("mmioAscend", {bad, lpck, 0u}), kMmioErrInvalidFileHandle);
        LIFT_CHECK_EQ_U32(f.call("mmioClose", {bad, 0u}), kMmioErrInvalidFileHandle);
        LIFT_CHECK_EQ_U32(f.call("mmioRead", {bad, buf, 4u}), 0u);  // 文档失败值仍是 0 字节
        // 已 close 的句柄对 mmioRead 也只是 0 字节（⛔ 不是 272 —— mmioRead 的失败值就是 0）
        LIFT_CHECK_EQ_U32(f.call("mmioRead", {hmmio, buf, 4u}), 0u);
        LIFT_CHECK_EQ_U32(f.call("CloseHandle", {h}), 1u);
        std::printf("[case] mmio-bad-handle-and-valid: 有效 HMMIO 读 4 字节 + close=0；"
                    "坏句柄 ascend/close=%u、read=0\n",
                    kMmioErrInvalidFileHandle);
    }

    // ---------------- ② 大小写不敏感 + ReadFile + GetFileSize + SetFilePointer ----------------
    {
        g_current_case = "case-insensitive-read";
        const std::uint32_t p_file = f.cstr("SUB\\A.TXT");
        const std::uint32_t h =
            f.call("CreateFileA", {p_file, kGenericRead, 0u, 0u, kOpenExisting, 0u, 0u});
        LIFT_CHECK_NE_U32(h, kInvalidHandleValue);  // 大小写不敏感命中了 sub/a.txt

        const std::uint32_t hi = f.zeroBuf(4);
        LIFT_CHECK_EQ_U32(f.call("GetFileSize", {h, hi}), 5u);
        LIFT_CHECK_EQ_U32(f.m.mem().rd32(hi), 0u);

        const std::uint32_t buf = f.zeroBuf(64);
        const std::uint32_t nread = f.zeroBuf(4);
        LIFT_CHECK_EQ_U32(f.call("ReadFile", {h, buf, 16u, nread, 0u}), 1u);
        LIFT_CHECK_EQ_U32(f.m.mem().rd32(nread), 5u);
        LIFT_CHECK(f.m.mem().readCString(buf) == "hello");

        // SetFilePointer(1, FILE_BEGIN) ⇒ 从第 2 个字节开始
        LIFT_CHECK_EQ_U32(f.call("SetFilePointer", {h, 1u, 0u, 0u}), 1u);
        f.m.mem().fillBytes(buf, 0, 64);  // 清掉上一次的字节：读到 "ello" 才算数
        LIFT_CHECK_EQ_U32(f.call("ReadFile", {h, buf, 16u, nread, 0u}), 1u);
        LIFT_CHECK_EQ_U32(f.m.mem().rd32(nread), 4u);
        LIFT_CHECK(f.m.mem().readCString(buf) == "ello");

        // EOF：真机是 TRUE + 0 字节（⛔ 不是 FALSE）
        LIFT_CHECK_EQ_U32(f.call("ReadFile", {h, buf, 16u, nread, 0u}), 1u);
        LIFT_CHECK_EQ_U32(f.m.mem().rd32(nread), 0u);
        LIFT_CHECK_EQ_U32(f.call("CloseHandle", {h}), 1u);
        std::printf("[case] case-insensitive-read: CreateFileA(\"SUB\\\\A.TXT\", GENERIC_READ, "
                    "OPEN_EXISTING) 命中宿主 sub/a.txt；GetFileSize=5（hi=0）；ReadFile=\"hello\"；"
                    "SetFilePointer(1) 后 ReadFile=\"ello\"（4 字节）；EOF=TRUE+0\n");
    }

    // ---------------- ③ FindFirstFileA / FindNextFileA / FindClose ----------------
    {
        g_current_case = "find-first-next-close";
        const std::uint32_t pat = f.cstr("sub\\*.*");
        const std::uint32_t fd = f.zeroBuf(kFindDataSize);
        const std::uint32_t h = f.call("FindFirstFileA", {pat, fd});
        LIFT_CHECK_NE_U32(h, kInvalidHandleValue);
        LIFT_CHECK_EQ_U32(f.m.mem().rd32(fd + kFdAttributes), kAttrArchive);
        LIFT_CHECK_EQ_U32(f.m.mem().rd32(fd + kFdSizeHigh), 0u);
        LIFT_CHECK_EQ_U32(f.m.mem().rd32(fd + kFdSizeLow), 5u);
        LIFT_CHECK(f.m.mem().readCString(fd + kFdFileName) == "a.txt");

        // sub 里此刻只有 a.txt ⇒ 下一次必须结束（FALSE + ERROR_NO_MORE_FILES(18)）
        const std::uint32_t more = f.call("FindNextFileA", {h, fd});
        LIFT_CHECK_EQ_U32(more, 0u);
        LIFT_CHECK_EQ_U32(f.m.cpu().shim.last_error, 18u);
        LIFT_CHECK_EQ_U32(f.call("FindClose", {h}), 1u);
        std::printf("[case] find-first-next-close: FindFirstFileA(\"sub\\\\*.*\") ⇒ 0x%08X，"
                    "cFileName=\"a.txt\"（attributes=0x%02X，size=5）；FindNextFileA=FALSE + "
                    "ERROR_NO_MORE_FILES(18)；FindClose=TRUE\n",
                    h, kAttrArchive);
    }

    // ---------------- ④ 属性 + 当前目录（相对路径落在 sub 下）----------------
    {
        g_current_case = "attributes-and-cwd";
        const std::uint32_t p_file = f.cstr("SUB\\a.txt");
        const std::uint32_t attrs = f.call("GetFileAttributesA", {p_file});
        LIFT_CHECK_NE_U32(attrs, kInvalidHandleValue);
        LIFT_CHECK((attrs & kAttrArchive) != 0u);   // 文件：ARCHIVE
        LIFT_CHECK((attrs & kAttrDirectory) == 0u);  // 不是目录
        const std::uint32_t p_dir = f.cstr("sub");
        LIFT_CHECK_EQ_U32(f.call("GetFileAttributesA", {p_dir}), kAttrDirectory);

        const std::uint32_t cdbuf = f.zeroBuf(260);
        LIFT_CHECK(f.call("GetCurrentDirectoryA", {260u, cdbuf}) > 0u);
        LIFT_CHECK(f.m.mem().readCString(cdbuf) == f.m.vfs().guestRoot());  // 缺省 = guestRoot

        LIFT_CHECK_EQ_U32(f.call("SetCurrentDirectoryA", {p_dir}), 1u);
        const std::string want_cwd = f.m.vfs().guestRoot() + "\\sub";
        // ★ 不断言"A 版返回的长度 == want_cwd.size()"：A 版按 **CP932 字节**返回长度，
        //   而 want_cwd 是 UTF-8（`天結` 在两种编码下字节数不同）。只要求"长度合理且小于缓冲"。
        const std::uint32_t n2 = f.call("GetCurrentDirectoryA", {260u, cdbuf});
        LIFT_CHECK(n2 > 0u && n2 < 260u);
        LIFT_CHECK(f.m.mem().readCString(cdbuf) == want_cwd);  // 读回来的是**新** cwd

        // 相对路径必须落在 sub 下（而不是 game_dir 根）
        const std::uint32_t p_b = f.cstr("b.txt");
        const std::uint32_t h =
            f.call("CreateFileA", {p_b, kGenericWrite, 0u, 0u, kCreateAlways, 0x80u, 0u});
        LIFT_CHECK_NE_U32(h, kInvalidHandleValue);
        LIFT_CHECK_EQ_U32(f.call("CloseHandle", {h}), 1u);
        LIFT_CHECK(fs::exists(tmp / "sub" / "b.txt"));
        LIFT_CHECK(!fs::exists(tmp / "b.txt"));  // ⛔ 没有落在根上
        std::printf("[case] attributes-and-cwd: GetFileAttributesA(\"SUB\\\\a.txt\")=0x%02X"
                    "（ARCHIVE、非目录）、\"sub\"=0x%02X；GetCurrentDirectoryA=\"%s\"；"
                    "SetCurrentDirectoryA(\"sub\") 后建 \"b.txt\" ⇒ 落在宿主 sub/b.txt\n",
                    kAttrArchive, kAttrDirectory, want_cwd.c_str());
    }

    // ---------------- ⑤ 越界：..\..\ 必须响亮失败，且不许夹回根里 ----------------
    {
        g_current_case = "escape-root-rejected";
        // cwd 现在是 <root>\sub ⇒ `..\..` 会越过唯一根
        f.m.cpu().shim.last_error = 0;
        const std::uint32_t p_escape = f.cstr("..\\..\\escape.txt");
        const std::uint32_t h =
            f.call("CreateFileA", {p_escape, kGenericWrite, 0u, 0u, kCreateAlways, 0x80u, 0u});
        LIFT_CHECK_EQ_U32(h, kInvalidHandleValue);
        LIFT_CHECK_NE_U32(f.m.cpu().shim.last_error, 0u);

        // ⛔ 两个方向都要查：没有逃出根（上级目录），也没有被"夹回根里"（tmp 自己）
        LIFT_CHECK(!fs::exists(tmp / "escape.txt"));
        LIFT_CHECK(!fs::exists(tmp.parent_path() / "escape.txt"));
        LIFT_CHECK(!fs::exists(tmp.parent_path().parent_path() / "escape.txt"));
        std::printf("[case] escape-root-rejected: CreateFileA(\"..\\\\..\\\\escape.txt\", CREATE_ALWAYS) "
                    "⇒ INVALID_HANDLE_VALUE + last_error=%u；宿主 tmp / tmp 的上一级 / 上两级都没有 "
                    "escape.txt（既没逃出根，也没夹回根里）\n",
                    f.m.cpu().shim.last_error);
    }

    // ---------------- ⑥ DeleteFileA + 失败码 2 ----------------
    {
        g_current_case = "delete-and-missing";
        // 先退回根（顺带验 SetCurrentDirectoryA("..") 的折叠）
        const std::uint32_t p_dotdot = f.cstr("..");
        LIFT_CHECK_EQ_U32(f.call("SetCurrentDirectoryA", {p_dotdot}), 1u);
        const std::uint32_t cdbuf = f.zeroBuf(260);
        LIFT_CHECK(f.call("GetCurrentDirectoryA", {260u, cdbuf}) > 0u);
        LIFT_CHECK(f.m.mem().readCString(cdbuf) == f.m.vfs().guestRoot());

        LIFT_CHECK(fs::exists(tmp / "sub" / "b.txt"));  // 前提（④ 建的）
        const std::uint32_t p_b = f.cstr("sub\\b.txt");
        LIFT_CHECK_EQ_U32(f.call("DeleteFileA", {p_b}), 1u);
        LIFT_CHECK(!fs::exists(tmp / "sub" / "b.txt"));

        f.m.cpu().shim.last_error = 0;
        LIFT_CHECK_EQ_U32(f.call("GetFileAttributesA", {p_b}), kInvalidHandleValue);
        LIFT_CHECK_EQ_U32(f.m.cpu().shim.last_error, 2u);  // ERROR_FILE_NOT_FOUND
        std::printf("[case] delete-and-missing: SetCurrentDirectoryA(\"..\") 回到根；"
                    "DeleteFileA(\"sub\\\\b.txt\")=TRUE（宿主文件消失）；"
                    "再 GetFileAttributesA ⇒ 0xFFFFFFFF + last_error=2\n");
    }

    // ---------------- ⑦ S6-1：`dwDesiredAccess = 0` 只查属性 ⇒ 不授予读/写，也不许截断 ----------------
    // 判据（Windows 文档）：access=0 = "neither"；`ReadFile`/`WriteFile` 必须失败（真实失败码
    // `ERROR_ACCESS_DENIED(5)` 是对文档的自洽选择，`<待核>`：该码本身未在真机采样）。
    // ⛔ 断言同时看**宿主盘**：最坏的失败形态是"返回 TRUE 但把文件清了"。
    {
        g_current_case = "access-zero-open";
        const std::uint32_t p_file = f.cstr("sub\\a.txt");

        f.m.cpu().shim.last_error = 0;
        const std::uint32_t h =
            f.call("CreateFileA", {p_file, 0u, 0u, 0u, kOpenExisting, 0x80u, 0u});
        LIFT_CHECK_NE_U32(h, kInvalidHandleValue);
        LIFT_CHECK(readHostFile(tmp / "sub" / "a.txt") == "hello");  // 没被顺手截断

        const std::uint32_t buf = f.zeroBuf(64);
        const std::uint32_t nread = f.zeroBuf(4);
        LIFT_CHECK_EQ_U32(f.call("ReadFile", {h, buf, 5u, nread, 0u}), 0u);
        LIFT_CHECK_EQ_U32(f.m.cpu().shim.last_error, kErrAccessDenied);
        LIFT_CHECK_EQ_U32(f.m.mem().rd32(nread), 0u);

        const std::uint32_t data = f.cstr("XX");
        const std::uint32_t nwritten = f.zeroBuf(4);
        f.m.cpu().shim.last_error = 0;
        LIFT_CHECK_EQ_U32(f.call("WriteFile", {h, data, 2u, nwritten, 0u}), 0u);
        LIFT_CHECK_EQ_U32(f.m.cpu().shim.last_error, kErrAccessDenied);
        LIFT_CHECK_EQ_U32(f.m.mem().rd32(nwritten), 0u);

        // 文档：`SetFilePointer` / `SetFilePointerEx` 的 hFile 必须带 GENERIC_READ 或 GENERIC_WRITE
        // ⇒ access=0 的句柄不许定位（FALSE + ERROR_ACCESS_DENIED）
        const std::uint32_t out8 = f.zeroBuf(8);
        f.m.cpu().shim.last_error = 0;
        LIFT_CHECK_EQ_U32(f.call("SetFilePointer", {h, 0u, 0u, kFileBegin}), kInvalidHandleValue);
        LIFT_CHECK_EQ_U32(f.m.cpu().shim.last_error, kErrAccessDenied);
        f.m.cpu().shim.last_error = 0;
        LIFT_CHECK_EQ_U32(f.call("SetFilePointerEx", {h, 0u, 0u, out8, kFileBegin}), 0u);
        LIFT_CHECK_EQ_U32(f.m.cpu().shim.last_error, kErrAccessDenied);

        LIFT_CHECK_EQ_U32(f.call("CloseHandle", {h}), 1u);

        // 宿主盘：内容与长度都没变（上面两次失败的副作用为零）
        LIFT_CHECK(readHostFile(tmp / "sub" / "a.txt") == "hello");
        std::error_code size_ec;
        const auto host_size = fs::file_size(tmp / "sub" / "a.txt", size_ec);
        LIFT_CHECK(!size_ec && host_size == 5u);

        // access=0 + CREATE_ALWAYS（已存在）⇒ **只保证不截断**。
        // ⚠ `<待核>`：真机在 access=0 时是否允许 CREATE_ALWAYS 打开/创建没有采样
        //   ⇒ 这里**不把返回码钉死**，只断言宿主内容（若将来改语义，这条仍成立）。
        f.m.cpu().shim.last_error = 0;
        const std::uint32_t h2 =
            f.call("CreateFileA", {p_file, 0u, 0u, 0u, kCreateAlways, 0x80u, 0u});
        LIFT_CHECK(readHostFile(tmp / "sub" / "a.txt") == "hello");
        if (h2 != kInvalidHandleValue) LIFT_CHECK_EQ_U32(f.call("CloseHandle", {h2}), 1u);

        // 顺带把 S6-1 的另一半也钉住：具体的 FILE_*_DATA 位与 GENERIC_ALL 必须被解出来
        const std::uint32_t p_bits = f.cstr("sub\\bits.txt");
        const std::uint32_t hb =
            f.call("CreateFileA", {p_bits, kGenericAll, 0u, 0u, kCreateAlways, 0u, 0u});
        LIFT_CHECK_NE_U32(hb, kInvalidHandleValue);
        const std::uint32_t word = f.cstr("bit");
        const std::uint32_t nw = f.zeroBuf(4);
        LIFT_CHECK_EQ_U32(f.call("WriteFile", {hb, word, 3u, nw, 0u}), 1u);
        LIFT_CHECK_EQ_U32(f.m.mem().rd32(nw), 3u);
        LIFT_CHECK_EQ_U32(f.call("CloseHandle", {hb}), 1u);

        const std::uint32_t hr =
            f.call("CreateFileA", {p_bits, kFileReadData, 0u, 0u, kOpenExisting, 0u, 0u});
        LIFT_CHECK_NE_U32(hr, kInvalidHandleValue);
        const std::uint32_t rb = f.zeroBuf(16);
        const std::uint32_t nr = f.zeroBuf(4);
        LIFT_CHECK_EQ_U32(f.call("ReadFile", {hr, rb, 16u, nr, 0u}), 1u);
        LIFT_CHECK_EQ_U32(f.m.mem().rd32(nr), 3u);
        LIFT_CHECK(f.m.mem().readCString(rb) == "bit");
        LIFT_CHECK_EQ_U32(f.call("CloseHandle", {hr}), 1u);

        // FILE_WRITE_DATA（具体的写位）也必须被解出来
        const std::uint32_t hw =
            f.call("CreateFileA", {p_bits, kFileWriteData, 0u, 0u, kOpenExisting, 0u, 0u});
        LIFT_CHECK_NE_U32(hw, kInvalidHandleValue);
        const std::uint32_t word2 = f.cstr("zip");
        LIFT_CHECK_EQ_U32(f.call("WriteFile", {hw, word2, 3u, nw, 0u}), 1u);
        LIFT_CHECK_EQ_U32(f.call("CloseHandle", {hw}), 1u);
        LIFT_CHECK(readHostFile(tmp / "sub" / "bits.txt") == "zip");  // 宿主盘真的被改写

        std::printf("[case] access-zero-open: CreateFileA(\"sub\\\\a.txt\", 0, 0, OPEN_EXISTING) "
                    "⇒ 句柄 0x%08X；ReadFile=FALSE+5、WriteFile=FALSE+5（宿主仍是 \"hello\"/5 字节）；"
                    "access=0+CREATE_ALWAYS 后宿主内容不变；GENERIC_ALL 可写、FILE_READ_DATA 可读\n",
                    h);
    }

    // ---------------- ⑧ S6-1：截断已有文件需要写权 ----------------
    {
        g_current_case = "truncate-needs-write";
        const std::uint32_t p_file = f.cstr("sub\\a.txt");
        f.m.cpu().shim.last_error = 0;
        const std::uint32_t h = f.call("CreateFileA", {p_file, kGenericRead, 0u, 0u,
                                                       kTruncateExisting, 0x80u, 0u});
        LIFT_CHECK_EQ_U32(h, kInvalidHandleValue);
        LIFT_CHECK_EQ_U32(f.m.cpu().shim.last_error, kErrAccessDenied);

        // 宿主盘：长度与内容都没变（⛔ 只读意图不许把文件清空）
        std::error_code size_ec;
        const auto host_size = fs::file_size(tmp / "sub" / "a.txt", size_ec);
        LIFT_CHECK(!size_ec && host_size == 5u);
        LIFT_CHECK(readHostFile(tmp / "sub" / "a.txt") == "hello");
        std::printf("[case] truncate-needs-write: CreateFileA(\"sub\\\\a.txt\", GENERIC_READ, "
                    "TRUNCATE_EXISTING) ⇒ INVALID_HANDLE_VALUE + last_error=%u；宿主仍是 "
                    "\"hello\"/5 字节（没有真截断）\n",
                    f.m.cpu().shim.last_error);
    }

    // ---------------- ⑨ S6-2：共享冲突是**双向**的，且只由访问位定义 ----------------
    {
        g_current_case = "share-mode-conflict";
        const std::uint32_t p_file = f.cstr("sub\\a.txt");

        // a) 两个 access=0 / share=0 的"属性探针"必须都能开（真机口径；旧实现误报 32）
        const std::uint32_t a1 =
            f.call("CreateFileA", {p_file, 0u, 0u, 0u, kOpenExisting, 0x80u, 0u});
        const std::uint32_t a2 =
            f.call("CreateFileA", {p_file, 0u, 0u, 0u, kOpenExisting, 0x80u, 0u});
        LIFT_CHECK_NE_U32(a1, kInvalidHandleValue);
        LIFT_CHECK_NE_U32(a2, kInvalidHandleValue);
        LIFT_CHECK_NE_U32(a1, a2);
        LIFT_CHECK_EQ_U32(f.call("CloseHandle", {a1}), 1u);
        LIFT_CHECK_EQ_U32(f.call("CloseHandle", {a2}), 1u);

        // b) 已有 GENERIC_READ + SHARE_READ，新请求 GENERIC_WRITE + share=0
        //    ⇒ 新 access 撞已有 share ⇒ 32
        const std::uint32_t b1 =
            f.call("CreateFileA", {p_file, kGenericRead, kShareRead, 0u, kOpenExisting, 0u, 0u});
        LIFT_CHECK_NE_U32(b1, kInvalidHandleValue);
        f.m.cpu().shim.last_error = 0;
        const std::uint32_t b2 =
            f.call("CreateFileA", {p_file, kGenericWrite, 0u, 0u, kOpenExisting, 0u, 0u});
        LIFT_CHECK_EQ_U32(b2, kInvalidHandleValue);
        LIFT_CHECK_EQ_U32(f.m.cpu().shim.last_error, kErrSharingViolation);
        LIFT_CHECK_EQ_U32(f.call("CloseHandle", {b1}), 1u);

        // c) 已有 GENERIC_READ + SHARE_READ|SHARE_WRITE，新请求 GENERIC_READ + share=0
        //    ⇒ **已有 access 撞新 share**（第二个方向；旧实现完全不看这一维）
        const std::uint32_t c1 = f.call("CreateFileA", {p_file, kGenericRead,
                                                        kShareRead | kShareWrite, 0u,
                                                        kOpenExisting, 0u, 0u});
        LIFT_CHECK_NE_U32(c1, kInvalidHandleValue);
        f.m.cpu().shim.last_error = 0;
        const std::uint32_t c2 =
            f.call("CreateFileA", {p_file, kGenericRead, 0u, 0u, kOpenExisting, 0u, 0u});
        LIFT_CHECK_EQ_U32(c2, kInvalidHandleValue);
        LIFT_CHECK_EQ_U32(f.m.cpu().shim.last_error, kErrSharingViolation);
        LIFT_CHECK(readHostFile(tmp / "sub" / "a.txt") == "hello");  // 被拒的打开没有副作用
        LIFT_CHECK_EQ_U32(f.call("CloseHandle", {c1}), 1u);

        // d) 判定跟着**活句柄**走（不是缓存）：关掉之后同样的打开成功
        const std::uint32_t d =
            f.call("CreateFileA", {p_file, kGenericRead, 0u, 0u, kOpenExisting, 0u, 0u});
        LIFT_CHECK_NE_U32(d, kInvalidHandleValue);
        LIFT_CHECK_EQ_U32(f.call("CloseHandle", {d}), 1u);

        std::printf("[case] share-mode-conflict: a) 两个 access=0/share=0 都能开（0x%08X/0x%08X）；"
                    "b) 已有 READ+SHARE_READ 后 WRITE+share=0 ⇒ 0xFFFFFFFF+%u；"
                    "c) 已有 READ+SHARE_READ|WRITE 后 READ+share=0 ⇒ 0xFFFFFFFF+%u；"
                    "d) 关句柄后同样的打开成功 0x%08X\n",
                    a1, a2, kErrSharingViolation, kErrSharingViolation, d);
    }

    // ---------------- ⑩ S6-4：FIND_DATA / GetFileTime 的四个时间是宿主真值 ----------------
    {
        g_current_case = "find-data-times";
        const std::uint32_t p_dir = f.cstr("timecheck");
        LIFT_CHECK_EQ_U32(f.call("CreateDirectoryA", {p_dir, 0u}), 1u);
        const std::uint32_t p_file = f.cstr("timecheck\\t.dat");
        const std::uint32_t h =
            f.call("CreateFileA", {p_file, kGenericWrite, 0u, 0u, kCreateAlways, 0u, 0u});
        LIFT_CHECK_NE_U32(h, kInvalidHandleValue);

        // 把 access / write 设成两个**不同**的过去时间 ⇒ 若实现仍拿 mtime 填三格，
        // access == write 必然成立，下面的"两两不等"会红。
        const std::int64_t now_seconds = std::chrono::duration_cast<std::chrono::seconds>(
                                             std::chrono::system_clock::now().time_since_epoch())
                                             .count();
        const std::int64_t want_creation = now_seconds - 5000;
        const std::int64_t want_access = now_seconds - 3000;
        const std::int64_t want_write = now_seconds - 1000;
        auto putFileTime = [&](std::uint32_t ea, std::int64_t unix_seconds) {
            const auto v = static_cast<std::uint64_t>(
                unix_seconds * 10000000ll + static_cast<std::int64_t>(kFileTimeEpochDelta));
            f.m.mem().wr32(ea, static_cast<std::uint32_t>(v & 0xFFFFFFFFull));
            f.m.mem().wr32(ea + 4u, static_cast<std::uint32_t>(v >> 32));
        };
        const std::uint32_t ct = f.zeroBuf(8);
        const std::uint32_t at = f.zeroBuf(8);
        const std::uint32_t wt = f.zeroBuf(8);
        putFileTime(ct, want_creation);
        putFileTime(at, want_access);
        putFileTime(wt, want_write);
        LIFT_CHECK_EQ_U32(f.call("SetFileTime", {h, ct, at, wt}), 1u);
        LIFT_CHECK_EQ_U32(f.call("CloseHandle", {h}), 1u);
        LIFT_CHECK(fs::exists(tmp / "timecheck" / "t.dat"));

        const std::uint32_t pat = f.cstr("timecheck\\*.*");
        const std::uint32_t fd = f.zeroBuf(kFindDataSize);
        const std::uint32_t fh = f.call("FindFirstFileA", {pat, fd});
        LIFT_CHECK_NE_U32(fh, kInvalidHandleValue);
        LIFT_CHECK(f.m.mem().readCString(fd + kFdFileName) == "t.dat");

        const std::uint64_t creation = readFileTime(f.m, fd + kFdCreationTime);
        const std::uint64_t access = readFileTime(f.m, fd + kFdLastAccessTime);
        const std::uint64_t write = readFileTime(f.m, fd + kFdLastWriteTime);
        auto unixOf = [](std::uint64_t ft) {
            return (static_cast<std::int64_t>(ft) - static_cast<std::int64_t>(kFileTimeEpochDelta)) /
                   10000000ll;
        };
        // ① 三个被 SetFileTime 设过的值必须真的落盘（±2s 容忍 100ns → 秒的截断）。
        //   ★ creation：Windows 用 ftCreationTime，macOS 用 setattrlist(ATTR_CMN_CRTIME)；
        //     其它 POSIX 写不了 birthtime ⇒ 保持"刚建"的值（只断言非 0 / 附近）。
#if defined(_WIN32) || defined(__APPLE__)
        LIFT_CHECK(std::llabs(unixOf(creation) - want_creation) <= 2);
#else
        LIFT_CHECK(unixOf(creation) > now_seconds - 600);
        LIFT_CHECK(unixOf(creation) < now_seconds + 600);
#endif
        LIFT_CHECK(std::llabs(unixOf(access) - want_access) <= 2);
        LIFT_CHECK(std::llabs(unixOf(write) - want_write) <= 2);
        // ② 三格不是同一个投影（creation / access / write 三个不同过去值）
        LIFT_CHECK(creation != access);
        LIFT_CHECK(creation != write);
        // ③ 不是"文件系统不支持 ⇒ 填 0"
        LIFT_CHECK(creation != 0u);

        // ④ GetFileTime 与 FIND_DATA 是**同一份**宿主真值（两处各算一次，结果应逐值相等）
        const std::uint32_t h2 =
            f.call("CreateFileA", {p_file, kGenericRead, 0u, 0u, kOpenExisting, 0u, 0u});
        LIFT_CHECK_NE_U32(h2, kInvalidHandleValue);
        const std::uint32_t gfc = f.zeroBuf(8);
        const std::uint32_t gfa = f.zeroBuf(8);
        const std::uint32_t gfw = f.zeroBuf(8);
        LIFT_CHECK_EQ_U32(f.call("GetFileTime", {h2, gfc, gfa, gfw}), 1u);
        LIFT_CHECK_EQ_U32(readFileTime(f.m, gfc), creation);
        LIFT_CHECK_EQ_U32(readFileTime(f.m, gfa), access);
        LIFT_CHECK_EQ_U32(readFileTime(f.m, gfw), write);
        LIFT_CHECK_EQ_U32(f.call("CloseHandle", {h2}), 1u);

        // 另外两条：dwReserved0/1 恒 0；8.3 短名（cAlternateFileName）不模拟
        LIFT_CHECK_EQ_U32(f.m.mem().rd32(fd + kFdReserved0), 0u);
        LIFT_CHECK_EQ_U32(f.m.mem().rd32(fd + kFdReserved1), 0u);
        LIFT_CHECK_EQ_U32(f.m.mem().rd8(fd + kFdAltName), 0u);
        LIFT_CHECK_EQ_U32(f.call("FindClose", {fh}), 1u);

        std::printf("[case] find-data-times: creation=%lld access=%lld write=%lld（Unix 秒；"
                    "access/write 由 SetFileTime 设成两个不同过去值，creation 仍是 now 附近）；"
                    "GetFileTime 与 FIND_DATA 逐值相等；dwReserved0/1=0；cAlternateFileName 为空\n",
                    static_cast<long long>(unixOf(creation)), static_cast<long long>(unixOf(access)),
                    static_cast<long long>(unixOf(write)));
    }

    // ---------------- ⑪ S6-6：SetFilePointerEx 七条（正/负/相对/越界/131/失败不动指针/87） ----------------
    {
        g_current_case = "set-file-pointer-ex";
        const std::uint32_t p_file = f.cstr("sub\\a.txt");
        const std::uint32_t h = f.call("CreateFileA", {p_file, kGenericRead | kGenericWrite, 0u,
                                                       0u, kOpenExisting, 0u, 0u});
        LIFT_CHECK_NE_U32(h, kInvalidHandleValue);
        const std::uint32_t out = f.zeroBuf(8);
        const std::uint32_t hi_size = f.zeroBuf(4);
        const std::uint32_t buf = f.zeroBuf(64);
        const std::uint32_t nread = f.zeroBuf(4);

        // ① 0 / FILE_BEGIN ⇒ 新位置 0
        LIFT_CHECK_EQ_U32(f.call("SetFilePointerEx", {h, 0u, 0u, out, kFileBegin}), 1u);
        LIFT_CHECK_EQ_U32(f.m.mem().rd32(out), 0u);
        LIFT_CHECK_EQ_U32(f.m.mem().rd32(out + 4u), 0u);

        // ② 2 / FILE_BEGIN ⇒ 2；随后读到 "llo"
        LIFT_CHECK_EQ_U32(f.call("SetFilePointerEx", {h, 2u, 0u, out, kFileBegin}), 1u);
        LIFT_CHECK_EQ_U32(f.m.mem().rd32(out), 2u);
        f.m.mem().fillBytes(buf, 0, 64);
        LIFT_CHECK_EQ_U32(f.call("ReadFile", {h, buf, 3u, nread, 0u}), 1u);
        LIFT_CHECK_EQ_U32(f.m.mem().rd32(nread), 3u);
        LIFT_CHECK(f.m.mem().readCString(buf) == "llo");

        // ③ -1 / FILE_CURRENT ⇒ 4（负相对移动）；随后读到 "o"
        LIFT_CHECK_EQ_U32(
            f.call("SetFilePointerEx", {h, 0xFFFFFFFFu, 0xFFFFFFFFu, out, kFileCurrent}), 1u);
        LIFT_CHECK_EQ_U32(f.m.mem().rd32(out), 4u);
        f.m.mem().fillBytes(buf, 0, 64);
        LIFT_CHECK_EQ_U32(f.call("ReadFile", {h, buf, 1u, nread, 0u}), 1u);
        LIFT_CHECK_EQ_U32(f.m.mem().rd32(nread), 1u);
        LIFT_CHECK(f.m.mem().readCString(buf) == "o");

        // ④ 0 / FILE_END ⇒ 5，且等于 GetFileSize 的低 32 位（两者配合）
        LIFT_CHECK_EQ_U32(f.call("SetFilePointerEx", {h, 0u, 0u, out, kFileEnd}), 1u);
        LIFT_CHECK_EQ_U32(f.m.mem().rd32(out), 5u);
        LIFT_CHECK_EQ_U32(f.call("GetFileSize", {h, hi_size}), 5u);
        LIFT_CHECK_EQ_U32(f.m.mem().rd32(hi_size), 0u);

        // ⑤ 100 / FILE_BEGIN ⇒ 100（越界不是错误），文件没有变大
        LIFT_CHECK_EQ_U32(f.call("SetFilePointerEx", {h, 100u, 0u, out, kFileBegin}), 1u);
        LIFT_CHECK_EQ_U32(f.m.mem().rd32(out), 100u);
        LIFT_CHECK_EQ_U32(f.call("GetFileSize", {h, hi_size}), 5u);
        std::error_code pos_ec;
        const auto pos_size = fs::file_size(tmp / "sub" / "a.txt", pos_ec);
        LIFT_CHECK(!pos_ec && pos_size == 5u);  // 宿主盘：越界 seek 没有把文件变大

        // ⑥ 回到 0，再 -100 / FILE_CURRENT ⇒ FALSE + ERROR_NEGATIVE_SEEK(131)，**指针不动**
        LIFT_CHECK_EQ_U32(f.call("SetFilePointerEx", {h, 0u, 0u, out, kFileBegin}), 1u);
        f.m.cpu().shim.last_error = 0;
        LIFT_CHECK_EQ_U32(
            f.call("SetFilePointerEx", {h, 0xFFFFFF9Cu, 0xFFFFFFFFu, out, kFileCurrent}), 0u);
        LIFT_CHECK_EQ_U32(f.m.cpu().shim.last_error, kErrNegativeSeek);
        LIFT_CHECK_EQ_U32(f.m.mem().rd32(out), 0u);  // 失败不写出参
        f.m.mem().fillBytes(buf, 0, 64);
        LIFT_CHECK_EQ_U32(f.call("ReadFile", {h, buf, 5u, nread, 0u}), 1u);
        LIFT_CHECK_EQ_U32(f.m.mem().rd32(nread), 5u);
        LIFT_CHECK(f.m.mem().readCString(buf) == "hello");  // 位置仍在 0

        // ⑦ 非法 dwMoveMethod ⇒ FALSE + ERROR_INVALID_PARAMETER(87)
        f.m.cpu().shim.last_error = 0;
        LIFT_CHECK_EQ_U32(f.call("SetFilePointerEx", {h, 0u, 0u, out, 3u}), 0u);
        LIFT_CHECK_EQ_U32(f.m.cpu().shim.last_error, kErrInvalidParameter);

        LIFT_CHECK_EQ_U32(f.call("CloseHandle", {h}), 1u);
        std::printf("[case] set-file-pointer-ex: ① 0/BEGIN=0 ② 2/BEGIN=2→\"llo\" "
                    "③ -1/CURRENT=4→\"o\" ④ 0/END=5==GetFileSize ⑤ 100/BEGIN=100（大小仍 5）"
                    " ⑥ -100/CURRENT=FALSE+131（仍读到 \"hello\"）⑦ method=3 ⇒ FALSE+87\n");
    }

    // ---------------- ⑫ CREATE_ALWAYS / OPEN_ALWAYS 命中已存在 ⇒ 成功 + last_error=183 ----------------
    // 文档（CreateFileA `dwCreationDisposition` 表）：这两个 disposition 在"文件已存在"时
    // **函数成功**，同时 last-error = ERROR_ALREADY_EXISTS(183)；其余 disposition 不置。
    // ⛔ 断言同时看**宿主盘**：183 只改 last_error，不许改变截断 / 不截断的既定语义。
    {
        g_current_case = "create-always-last-error";
        const std::uint32_t p_file = f.cstr("sub\\reuse.txt");
        const std::uint32_t nwritten = f.zeroBuf(4);

        // ① 首次 CREATE_ALWAYS（文件不存在）⇒ 句柄有效，且 last_error **没有**被写成 183
        f.m.cpu().shim.last_error = 0;
        const std::uint32_t h1 =
            f.call("CreateFileA", {p_file, kGenericWrite, 0u, 0u, kCreateAlways, 0x80u, 0u});
        LIFT_CHECK_NE_U32(h1, kInvalidHandleValue);
        LIFT_CHECK_EQ_U32(f.m.cpu().shim.last_error, 0u);
        const std::uint32_t first = f.cstr("first");
        LIFT_CHECK_EQ_U32(f.call("WriteFile", {h1, first, 5u, nwritten, 0u}), 1u);
        LIFT_CHECK_EQ_U32(f.call("CloseHandle", {h1}), 1u);
        LIFT_CHECK(readHostFile(tmp / "sub" / "reuse.txt") == "first");

        // ② 第二次 CREATE_ALWAYS（已存在）⇒ 句柄有效 + 183；并按 disposition 语义**截断**
        f.m.cpu().shim.last_error = 0;
        const std::uint32_t h2 =
            f.call("CreateFileA", {p_file, kGenericWrite, 0u, 0u, kCreateAlways, 0x80u, 0u});
        LIFT_CHECK_NE_U32(h2, kInvalidHandleValue);
        LIFT_CHECK_EQ_U32(f.m.cpu().shim.last_error, kErrAlreadyExists);
        LIFT_CHECK_EQ_U32(f.call("CloseHandle", {h2}), 1u);
        LIFT_CHECK(readHostFile(tmp / "sub" / "reuse.txt").empty());
        {
            std::error_code size_ec;
            const auto host_size = fs::file_size(tmp / "sub" / "reuse.txt", size_ec);
            LIFT_CHECK(!size_ec && host_size == 0u);
        }

        // ③ OPEN_ALWAYS（已存在）⇒ 句柄有效 + 183；但**不**截断（写进去的内容留下）
        f.m.cpu().shim.last_error = 0;
        const std::uint32_t h3 =
            f.call("CreateFileA", {p_file, kGenericWrite, 0u, 0u, kOpenAlways, 0x80u, 0u});
        LIFT_CHECK_NE_U32(h3, kInvalidHandleValue);
        LIFT_CHECK_EQ_U32(f.m.cpu().shim.last_error, kErrAlreadyExists);
        const std::uint32_t keep = f.cstr("keep");
        LIFT_CHECK_EQ_U32(f.call("WriteFile", {h3, keep, 4u, nwritten, 0u}), 1u);
        LIFT_CHECK_EQ_U32(f.call("CloseHandle", {h3}), 1u);
        LIFT_CHECK(readHostFile(tmp / "sub" / "reuse.txt") == "keep");

        // ④ OPEN_ALWAYS（不存在）⇒ 句柄有效，last_error **不是** 183（新建空文件）
        const std::uint32_t p_fresh = f.cstr("sub\\fresh.txt");
        f.m.cpu().shim.last_error = 0;
        const std::uint32_t h4 =
            f.call("CreateFileA", {p_fresh, kGenericWrite, 0u, 0u, kOpenAlways, 0x80u, 0u});
        LIFT_CHECK_NE_U32(h4, kInvalidHandleValue);
        LIFT_CHECK_EQ_U32(f.m.cpu().shim.last_error, 0u);
        LIFT_CHECK_EQ_U32(f.call("CloseHandle", {h4}), 1u);
        {
            std::error_code size_ec;
            const auto host_size = fs::file_size(tmp / "sub" / "fresh.txt", size_ec);
            LIFT_CHECK(!size_ec && host_size == 0u);
        }

        // ⑤ 其余 disposition 命中已存在文件**不置** 183（OPEN_EXISTING / TRUNCATE_EXISTING）
        f.m.cpu().shim.last_error = 0;
        const std::uint32_t h5 =
            f.call("CreateFileA", {p_file, kGenericRead, 0u, 0u, kOpenExisting, 0u, 0u});
        LIFT_CHECK_NE_U32(h5, kInvalidHandleValue);
        LIFT_CHECK_EQ_U32(f.m.cpu().shim.last_error, 0u);
        LIFT_CHECK_EQ_U32(f.call("CloseHandle", {h5}), 1u);

        f.m.cpu().shim.last_error = 0;
        const std::uint32_t h6 =
            f.call("CreateFileA", {p_file, kGenericWrite, 0u, 0u, kTruncateExisting, 0x80u, 0u});
        LIFT_CHECK_NE_U32(h6, kInvalidHandleValue);
        LIFT_CHECK_EQ_U32(f.m.cpu().shim.last_error, 0u);
        LIFT_CHECK_EQ_U32(f.call("CloseHandle", {h6}), 1u);

        // ⑥ 失败的 disposition 也不许"顺手"写成 183：CREATE_NEW 命中已存在 ⇒ 80
        f.m.cpu().shim.last_error = 0;
        const std::uint32_t h7 =
            f.call("CreateFileA", {p_file, kGenericWrite, 0u, 0u, kCreateNew, 0x80u, 0u});
        LIFT_CHECK_EQ_U32(h7, kInvalidHandleValue);
        LIFT_CHECK_EQ_U32(f.m.cpu().shim.last_error, kErrFileExists);

        std::printf("[case] create-always-last-error: ① 首次 CREATE_ALWAYS ⇒ 0x%08X + last_error=0；"
                    "② 再次 CREATE_ALWAYS ⇒ 0x%08X + last_error=%u（宿主被截断成 0 字节）；"
                    "③ OPEN_ALWAYS(存在) ⇒ 0x%08X + %u 且内容保留 \"keep\"；"
                    "④ OPEN_ALWAYS(不存在) ⇒ 新建空文件 + 非 183；"
                    "⑤ OPEN_EXISTING / TRUNCATE_EXISTING 均非 183；⑥ CREATE_NEW(存在) ⇒ 0xFFFFFFFF+%u\n",
                    h1, h2, kErrAlreadyExists, h3, kErrAlreadyExists, kErrFileExists);
    }

    // ---------------- ⑬ 标准句柄三元组：SetStdHandle 存值 / GetFileType 按真实种类 / GetConsoleMode 只认控制台 ----------------
    // 判据（REQ-01M6K69K9HM3ETCDNMJWPHGXJC，文档 = MSDN 的 GetFileType / GetConsoleMode / SetStdHandle）：
    //   · `CreateFileA` 打开的真文件 ⇒ `GetFileType` = FILE_TYPE_DISK(1)（⛔ 旧实现恒 2）；
    //   · 同一个文件句柄 ⇒ `GetConsoleMode` = 0 + ERROR_INVALID_HANDLE(6)（⛔ 旧实现恒成功）；
    //   · `SetStdHandle(STD_OUTPUT, h)` 之后 `GetStdHandle(STD_OUTPUT)` 返回 h；恢复原值也成立；
    //   · 没动过的标准槽仍是"字符设备"（启动路径现状：`GetFileType` = 2、`GetConsoleMode` 成功）。
    {
        g_current_case = "std-handles-triple";
        const std::uint32_t p_file = f.cstr("sub\\a.txt");
        const std::uint32_t h =
            f.call("CreateFileA", {p_file, kGenericRead, 0u, 0u, kOpenExisting, 0u, 0u});
        LIFT_CHECK_NE_U32(h, kInvalidHandleValue);

        // ① 真文件 ≠ 字符设备；也不是控制台
        LIFT_CHECK_EQ_U32(f.call("GetFileType", {h}), kFileTypeDisk);
        const std::uint32_t mode = f.zeroBuf(4);
        f.m.cpu().shim.last_error = 0;
        LIFT_CHECK_EQ_U32(f.call("GetConsoleMode", {h, mode}), 0u);
        LIFT_CHECK_EQ_U32(f.m.cpu().shim.last_error, kErrInvalidHandle);

        // ② 没动过的标准槽：字符设备 + 控制台模式（启动路径的现状，⛔ 不许因为这次修正而改变）
        const std::uint32_t in = f.call("GetStdHandle", {kStdInput});
        const std::uint32_t out = f.call("GetStdHandle", {kStdOutput});
        const std::uint32_t err = f.call("GetStdHandle", {kStdError});
        LIFT_CHECK_NE_U32(in, 0u);
        LIFT_CHECK_NE_U32(out, 0u);
        LIFT_CHECK_NE_U32(err, 0u);
        LIFT_CHECK_EQ_U32(f.call("GetFileType", {in}), kFileTypeChar);
        LIFT_CHECK_EQ_U32(f.call("GetFileType", {out}), kFileTypeChar);
        LIFT_CHECK_EQ_U32(f.call("GetFileType", {err}), kFileTypeChar);
        LIFT_CHECK_EQ_U32(f.call("GetConsoleMode", {out, mode}), 1u);

        // ③ SetStdHandle 真的存值（⛔ 旧实现只返回 1、什么都不存）
        LIFT_CHECK_EQ_U32(f.call("SetStdHandle", {kStdOutput, h}), 1u);
        LIFT_CHECK_EQ_U32(f.call("GetStdHandle", {kStdOutput}), h);
        // 换到那一槽的仍是**文件**句柄 ⇒ 类型跟着句柄走（不是"标准槽就一定是字符设备"）
        LIFT_CHECK_EQ_U32(f.call("GetFileType", {h}), kFileTypeDisk);
        f.m.cpu().shim.last_error = 0;
        LIFT_CHECK_EQ_U32(f.call("GetConsoleMode", {h, mode}), 0u);
        LIFT_CHECK_EQ_U32(f.m.cpu().shim.last_error, kErrInvalidHandle);
        // 别的槽不受影响
        LIFT_CHECK_EQ_U32(f.call("GetStdHandle", {kStdInput}), in);
        LIFT_CHECK_EQ_U32(f.call("GetStdHandle", {kStdError}), err);

        // ④ 恢复原值也成立（进程级表就是"最后一次写的值"）
        LIFT_CHECK_EQ_U32(f.call("SetStdHandle", {kStdOutput, out}), 1u);
        LIFT_CHECK_EQ_U32(f.call("GetStdHandle", {kStdOutput}), out);
        LIFT_CHECK_EQ_U32(f.call("GetFileType", {out}), kFileTypeChar);
        LIFT_CHECK_EQ_U32(f.call("GetConsoleMode", {out, mode}), 1u);

        // ⑤ 非法 nStdHandle ⇒ 0（真实失败值 + 错误码），⛔ 不是静默成功
        f.m.cpu().shim.last_error = 0;
        LIFT_CHECK_EQ_U32(f.call("GetStdHandle", {kStdOutput + 100u}), 0u);
        LIFT_CHECK_EQ_U32(f.m.cpu().shim.last_error, kErrInvalidHandle);

        LIFT_CHECK_EQ_U32(f.call("CloseHandle", {h}), 1u);
        std::printf("[case] std-handles-triple: CreateFileA ⇒ 0x%08X；GetFileType=1"
                    "（FILE_TYPE_DISK）、GetConsoleMode=FALSE+%u；默认标准槽 0x%08X/0x%08X/0x%08X "
                    "⇒ GetFileType=2 且 GetConsoleMode=TRUE；SetStdHandle(STD_OUTPUT, h) 后 "
                    "GetStdHandle 返回 h，恢复后回到 0x%08X\n",
                    h, kErrInvalidHandle, in, out, err, out);
    }

    // ---------------- ⑭ 只读安装树内容缓存：命中的字节 / 大小 / 错误码与不缓存**逐位一致** ----------------
    // 判据（C7，`runtime/vfs.h` 的 C7 段）：
    //   ① **缓存命中**（第二次打开）与**不缓存**（`--vfs-cache-mb 0` ⇒ 预算 0）在
    //      `GetFileSize` / `ReadFile` 的字节与长度 / `SetFilePointer` / EOF 语义上完全一致，
    //      且两边都等于宿主上那份字节（256 字节**全值域**，含 0x00 / 0xFF ⇒ 不是"文本碰巧相等"）；
    //   ② 错误码不变：目录 ⇒ 5、不存在 ⇒ 2（缓存命中路径不许把这两条变成成功）；
    //   ③ **失效**：安装树那份在运行期被改写（size 也变）⇒ 下一次打开必须读到**新**内容
    //      （条目被 `size+mtime` 校验丢弃，`stale` 计数 +1），⛔ 不是静默旧字节；
    //   ④ 预算 = 0 时**同一段断言照样过**，且 `hits` 恒 0（证明"关档也通过"）。
    // ★ 为什么这一段便宜：只在 `$env:TEMP` 下造一个 256 字节文件 + 一个 appdata 目录，不碰游戏 / LFS。
    {
        g_current_case = "vfs-read-cache-parity";
        // 造"安装树"（宿主侧直接写 = 只读来源；写覆盖层只读的是**产品路径**，不是这个夹具）
        std::string payload;
        for (int i = 0; i < 256; ++i) payload.push_back(static_cast<char>(i));
        const fs::path inst_dir = tmp / "inst";
        const fs::path inst_file = inst_dir / "sub" / "blob.bin";
        std::error_code mk_ec;
        fs::create_directories(inst_file.parent_path(), mk_ec);
        writeHostFile(inst_file, payload);
        // 写覆盖层启用（= "安装树只读"这条前提成立）⇒ 内容缓存对"纯读 + OPEN_EXISTING + 安装树下"生效
        f.m.vfs().setAppDataDir(pathToUtf8(tmp / "appdata"));

        const std::uint32_t p_file = f.cstr("C:\\lift-game\\inst\\sub\\blob.bin");
        const std::uint32_t buf = f.zeroBuf(512);
        const std::uint32_t nread = f.zeroBuf(4);
        const std::uint32_t hi = f.zeroBuf(4);

        // 同一段断言跑两档：预算 256 MiB（开档；第 2 趟必命中）与 0（关档；两趟都不命中）
        auto readCase = [&](const std::string& want, std::uint32_t want_size) {
            const std::uint32_t h =
                f.call("CreateFileA", {p_file, kGenericRead, kShareRead, 0u, kOpenExisting, 0u, 0u});
            LIFT_CHECK_NE_U32(h, kInvalidHandleValue);
            LIFT_CHECK_EQ_U32(f.call("GetFileSize", {h, hi}), want_size);
            LIFT_CHECK_EQ_U32(f.m.mem().rd32(hi), 0u);
            f.m.mem().fillBytes(buf, 0xCC, 512);
            LIFT_CHECK_EQ_U32(f.call("ReadFile", {h, buf, 512u, nread, 0u}), 1u);
            LIFT_CHECK_EQ_U32(f.m.mem().rd32(nread), want_size);
            std::vector<std::uint8_t> got(want_size, 0);
            if (want_size != 0) f.m.mem().readBytes(buf, got.data(), got.size());
            LIFT_CHECK(std::memcmp(got.data(), want.data(), want.size()) == 0);  // 逐字节
            // EOF：真机 TRUE + 0 字节（缓存句柄必须同一条）
            LIFT_CHECK_EQ_U32(f.call("ReadFile", {h, buf, 8u, nread, 0u}), 1u);
            LIFT_CHECK_EQ_U32(f.m.mem().rd32(nread), 0u);
            // 定位 + 局部读：从文件中间（`want_size/2`）读 4 字节（偏移按内容长度算，⛔ 不写死 0x81）
            LIFT_CHECK(want_size >= 8u);
            const std::uint32_t off = want_size / 2u;
            LIFT_CHECK_EQ_U32(f.call("SetFilePointer", {h, off, 0u, 0u}), off);
            f.m.mem().fillBytes(buf, 0, 512);
            LIFT_CHECK_EQ_U32(f.call("ReadFile", {h, buf, 4u, nread, 0u}), 1u);
            LIFT_CHECK_EQ_U32(f.m.mem().rd32(nread), 4u);
            std::uint32_t want4 = 0;
            for (int i = 0; i < 4; ++i) {
                want4 |= static_cast<std::uint32_t>(static_cast<std::uint8_t>(want[off + i])) << (8 * i);
            }
            LIFT_CHECK_EQ_U32(f.m.mem().rd32(buf), want4);
            // 定位**越过 EOF**：允许（真机 SetFilePointer 不查边界）⇒ 读回来 TRUE + 0（不是失败）
            LIFT_CHECK_EQ_U32(f.call("SetFilePointer", {h, want_size + 100u, 0u, 0u}), want_size + 100u);
            LIFT_CHECK_EQ_U32(f.call("ReadFile", {h, buf, 8u, nread, 0u}), 1u);
            LIFT_CHECK_EQ_U32(f.m.mem().rd32(nread), 0u);
            // 负位置：FALSE + ERROR_NEGATIVE_SEEK(131)，且**指针不动**（文档："not moved"）
            f.m.cpu().shim.last_error = 0;
            LIFT_CHECK_EQ_U32(f.call("SetFilePointer", {h, 0xFFFFFFFFu, 0u, 0u}), 0xFFFFFFFFu);
            LIFT_CHECK_EQ_U32(f.m.cpu().shim.last_error, 131u);
            LIFT_CHECK_EQ_U32(f.call("SetFilePointer", {h, 0u, 0u, 1u}), want_size + 100u);
            LIFT_CHECK_EQ_U32(f.call("CloseHandle", {h}), 1u);
        };

        // ---- ① 预算 256 MiB：第 1 次未命中（存入）、第 2 次命中 ⇒ 两趟都必须与宿主字节一致 ----
        f.m.vfs().setReadCacheBudgetMb(256);
        f.m.vfs().clearReadCache();
        readCase(payload, 256u);  // 未命中（真打开 + 存入）
        readCase(payload, 256u);  // 命中
        {
            const lift::Vfs::ReadCacheStats st = f.m.vfs().readCacheStats();
            LIFT_CHECK(st.stores >= 1);      // 第 1 趟存进去了
            LIFT_CHECK(st.hits >= 1);        // 第 2 趟真的命中了（否则这段断言没测到缓存）
            LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(st.entries), 1);
            LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(st.bytes), 256);
        }

        // ---- ② 错误码不变：目录 ⇒ 5、不存在 ⇒ 2（缓存开着的档）----
        {
            const std::uint32_t p_dir = f.cstr("C:\\lift-game\\inst\\sub");
            f.m.cpu().shim.last_error = 0;
            LIFT_CHECK_EQ_U32(
                f.call("CreateFileA", {p_dir, kGenericRead, 0u, 0u, kOpenExisting, 0u, 0u}),
                kInvalidHandleValue);
            LIFT_CHECK_EQ_U32(f.m.cpu().shim.last_error, kErrAccessDenied);
            const std::uint32_t p_missing = f.cstr("C:\\lift-game\\inst\\sub\\nope.bin");
            f.m.cpu().shim.last_error = 0;
            LIFT_CHECK_EQ_U32(
                f.call("CreateFileA", {p_missing, kGenericRead, 0u, 0u, kOpenExisting, 0u, 0u}),
                kInvalidHandleValue);
            LIFT_CHECK_EQ_U32(f.m.cpu().shim.last_error, 2u);  // ERROR_FILE_NOT_FOUND
        }

        // ---- ③ 失效：宿主侧改写（size 变）⇒ 必须读到新内容（条目被校验 stat 丢弃）----
        std::string second = payload.substr(0, 100);
        second[0] = static_cast<char>(0x7F);
        writeHostFile(inst_file, second);
        readCase(second, 100u);
        readCase(second, 100u);
        LIFT_CHECK(f.m.vfs().readCacheStats().stale >= 1);  // 旧条目是被**校验**丢掉的

        // ---- ④ 预算 = 0（关档）：同一段断言再跑一遍，且命中恒 0 ----
        f.m.vfs().setReadCacheBudgetMb(0);
        f.m.vfs().clearReadCache();
        readCase(second, 100u);
        readCase(second, 100u);
        {
            const lift::Vfs::ReadCacheStats st = f.m.vfs().readCacheStats();
            LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(st.hits), 0);
            LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(st.stores), 0);
        }
        // 还原预算（这条夹具之后的用例若也要读安装树，行为仍然确定）
        f.m.vfs().setReadCacheBudgetMb(256);
        std::printf("[case] vfs-read-cache-parity: 256 字节全值域文件；预算 256 MiB 下第 2 次打开命中"
                    "（stores>=1 / hits>=1），命中与关档（预算 0）的 GetFileSize / ReadFile / "
                    "SetFilePointer / EOF 逐位一致；目录=5、不存在=2 不变；宿主改写后 stale>=1 且读到"
                    "新内容（100 字节）\n");
    }

    // ---------------- ⑮ 安装树目录索引：开 / 关两档的解析结论**逐字节相同** ----------------
    // 判据（C5；口径见 `runtime/vfs.h` 的 C5 段与 `lookupSegmentIndexed` 的注释）：
    //   ① 探针覆盖：精确 / ASCII 大小写变体 / 非 ASCII（精确 + 变体）/ **中间段是文件** /
    //      最后一段缺失 / 中间目录缺失 / 最后一段是目录 / `..` 越界，且每条 × `must_exist∈{t,f}`
    //      × `resolve_case∈{t,f}`；
    //   ② `setDirIndexEnabled(true)` 与 `false` 两档的 `ok / host / error` **逐字节相同**
    //      （"索引只替代价、不替语义"的判据；`[notdir]` / `[notfound]` / `[ambiguous]` 的 tag 分岔
    //      最容易在这里露出来）；
    //   ③ 索引真的被用了：建表次数 ≥ 1、走索引的段查询 ≥ 探针数、**表里记下的条目数 == 那三个
    //      宿主目录的条目数**（根 / pidx / pidx/sub）。★ 最后这一条是"隔一项建表"那类变异的判据：
    //      在**大小写不敏感**的宿主（Windows）上"少建一项"不会改变 resolve 的结论（精确 stat 会
    //      兜住）⇒ 只能从表的**规模**看出来。关档那一档再断言建表 / 段查询都归 0。
    // ★ 正解析缓存必须关掉：两层一起开时，第二档可能直接从正表拿答案 ⇒ 索引根本不被查，
    //   "开↔关逐位相同"就变成"两层都没测到"。负表在每条探针之前换代（同理）。
    {
        g_current_case = "vfs-dir-index-parity";
        makePathProbeTree(tmp);
        // 写覆盖层启用 = "安装树只读"这条前提成立 ⇒ 目录索引才可用（`Vfs::dirIndexUsable()`）
        f.m.vfs().setAppDataDir(pathToUtf8(tmp / "appdata"));
        // ★ 从空索引 / 空计数开始：⑭ 也开着索引、在同一个 `tmp` 上建过表。
        f.m.vfs().clearDirIndex();
        f.m.vfs().setPositiveCacheEnabled(false);

        struct ArmResult {
            bool ok = false;
            std::string host;
            std::string error;
            std::string label;
            bool must_exist = true;
            bool resolve_case = true;
        };
        // 一档 = 固定 `index_on` 跑完**全部**探针 × 组合（顺序固定 ⇒ 失败时能点名是哪一条）
        auto runAll = [&](bool index_on) {
            f.m.vfs().setDirIndexEnabled(index_on);  // 值变化时自己清表（A/B 两档各自从空表起来）
            std::vector<ArmResult> out;
            for (const PathProbe& p : kPathProbes) {
                for (int mi = 0; mi < 2; ++mi) {
                    for (int rc = 0; rc < 2; ++rc) {
                        ArmResult r;
                        r.must_exist = mi == 1;
                        r.resolve_case = rc == 1;
                        r.label = std::string(p.label) + "（must_exist=" +
                                  (r.must_exist ? "true" : "false") + " resolve_case=" +
                                  (r.resolve_case ? "true" : "false") + "）";
                        f.m.vfs().invalidatePathCache();  // 负表换代：别的组合 / 上一档不许替这一条回答
                        r.ok = f.m.vfs().resolve(p.guest, &r.host, &r.error, r.must_exist,
                                                 r.resolve_case);
                        out.push_back(std::move(r));
                    }
                }
            }
            return out;
        };

        const std::vector<ArmResult> on = runAll(true);
        const lift::Vfs::PathResolveStats st_on = f.m.vfs().pathResolveStats();
        LIFT_CHECK(st_on.dir_index_builds >= 1);
        LIFT_CHECK(st_on.dir_index_lookups >= on.size());
        {
            // ★ 期望值**按宿主事实算**（⛔ 不写死数字）：本用例的探针会让 3 个宿主目录进表 ——
            //   根 / pidx / pidx/sub；另外 `pidx\SUB\BLOB.BIN` 那条探针在**大小写不敏感**的宿主上
            //   会让同一个物理目录以 `…\SUB` 这个文本键**再建一张表**（精确 stat 命中时
            //   `real_name` 保留**调用方拼写** —— 与 `lookupSegment` 逐字一致；⛔ 不是 bug，只是内存）。
            std::error_code wec;
            std::size_t want = countHostEntries(tmp) + countHostEntries(tmp / "pidx") +
                               countHostEntries(tmp / "pidx" / "sub");
            if (fs::is_directory(tmp / "pidx" / "SUB", wec) && !wec) {
                want += countHostEntries(tmp / "pidx" / "SUB");
            }
            if (st_on.dir_index_entries != want) {
                lift_test::failf(__FILE__, __LINE__,
                                 "目录索引没有把被探到的目录整个记下来：表里 %llu 项，目录里 %zu 项"
                                 "（根 / pidx / pidx/sub 的条目数之和）；建表 %llu 次",
                                 static_cast<unsigned long long>(st_on.dir_index_entries), want,
                                 static_cast<unsigned long long>(st_on.dir_index_builds));
            }
        }
        const std::vector<ArmResult> off = runAll(false);
        LIFT_CHECK(on.size() == off.size());
        std::size_t compared = 0;
        for (std::size_t i = 0; i < on.size() && i < off.size(); ++i) {
            compared += 1;
            if (on[i].ok != off[i].ok || on[i].host != off[i].host || on[i].error != off[i].error) {
                lift_test::failf(__FILE__, __LINE__,
                                 "目录索引开 / 关两档的结论不同：%s\n"
                                 "  index=on : ok=%d host=\"%s\" error=\"%s\"\n"
                                 "  index=off: ok=%d host=\"%s\" error=\"%s\"",
                                 off[i].label.c_str(), on[i].ok ? 1 : 0, on[i].host.c_str(),
                                 on[i].error.c_str(), off[i].ok ? 1 : 0, off[i].host.c_str(),
                                 off[i].error.c_str());
            }
        }
        LIFT_CHECK(compared == on.size());
        // 关档真的关掉了（⛔ 不是两档都开 / 都关）：关档那一档一次表都不建、一次索引都不查
        const lift::Vfs::PathResolveStats st_off = f.m.vfs().pathResolveStats();
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(st_off.dir_index_builds), 0);
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(st_off.dir_index_lookups), 0);
        // 还原默认档（后面的用例 / 收尾要的是默认档）
        f.m.vfs().setDirIndexEnabled(true);
        f.m.vfs().setPositiveCacheEnabled(true);
        f.m.vfs().clearDirIndex();
        std::printf("[case] vfs-dir-index-parity: %zu 条探针 × must_exist{true,false} × "
                    "resolve_case{true,false} = %zu 次解析；索引开 / 关两档 ok / host / error 逐字节相同；"
                    "索引档 建表=%llu 次 走索引的段查询=%llu 次 表里=%llu 项（= 根/pidx/pidx/sub 的条目数）；"
                    "关档 建表=0 段查询=0\n",
                    sizeof(kPathProbes) / sizeof(kPathProbes[0]), on.size(),
                    static_cast<unsigned long long>(st_on.dir_index_builds),
                    static_cast<unsigned long long>(st_on.dir_index_lookups),
                    static_cast<unsigned long long>(st_on.dir_index_entries));
    }

    // ---------------- ⑯ 正解析缓存：开 / 关两档同 + **写后读**（影子新建 / 删除必须换代）----------------
    // 判据（C8；口径见 `runtime/vfs.h` 的 C8 段与 `PositiveEntry` 的注释）：
    //   ① 与 ⑮ 同一张探针表：`setPositiveCacheEnabled(true)` 与 `false` 两档的 `ok / host / error`
    //      **逐字节相同**（每条探针解析**两次**：第二次必须命中正表 —— 否则这段断言没测到正表）；
    //      索引两档都开着 ⇒ 这一档只比"正表"这一个变量。
    //   ② **写后读**：影子不存在 ⇒ 解析失败（负结论进表）→ `CreateFileA(CREATE_ALWAYS)` 在影子里
    //      建出来 → 再解析**必须成功**（换代）→ 再解析一次（这一次走**正表**）→ `DeleteFileA` →
    //      再解析**必须失败**（正表里那条宿主路径不许再答一次）。
    //      ★ 这两步就是变异的判据：删 `invalidatePathCache` 的换代 ⇒ ②的第二段红；删正表的代比较
    //        ⇒ ②的最后一段红。
    {
        g_current_case = "vfs-resolve-cache-parity";
        makePathProbeTree(tmp);
        f.m.vfs().setAppDataDir(pathToUtf8(tmp / "appdata"));
        f.m.vfs().clearDirIndex();
        f.m.vfs().setDirIndexEnabled(true);  // 两档都开（本用例只比正表）

        struct ArmResult {
            bool ok = false;
            std::string host;
            std::string error;
            std::string label;
        };
        auto runAll = [&](bool positive_on) {
            f.m.vfs().setPositiveCacheEnabled(positive_on);
            std::vector<ArmResult> out;
            for (const PathProbe& p : kPathProbes) {
                for (int mi = 0; mi < 2; ++mi) {
                    for (int rc = 0; rc < 2; ++rc) {
                        const bool must_exist = mi == 1;
                        const bool resolve_case = rc == 1;
                        ArmResult r;
                        r.label = std::string(p.label) + "（must_exist=" +
                                  (must_exist ? "true" : "false") + " resolve_case=" +
                                  (resolve_case ? "true" : "false") + "）";
                        f.m.vfs().invalidatePathCache();  // 从"没有缓存结论"起步 ⇒ 第一次算、第二次命中
                        std::string host1;
                        std::string err1;
                        (void)f.m.vfs().resolve(p.guest, &host1, &err1, must_exist, resolve_case);
                        r.ok = f.m.vfs().resolve(p.guest, &r.host, &r.error, must_exist, resolve_case);
                        out.push_back(std::move(r));
                    }
                }
            }
            return out;
        };

        const std::vector<ArmResult> on = runAll(true);
        const lift::Vfs::PathResolveStats st_on = f.m.vfs().pathResolveStats();
        LIFT_CHECK(st_on.positive_hits >= 1);    // 第二次解析真的命中了正表（否则这段没测到缓存）
        LIFT_CHECK(st_on.positive_stores >= 1);
        const std::vector<ArmResult> off = runAll(false);
        LIFT_CHECK(on.size() == off.size());
        std::size_t compared = 0;
        for (std::size_t i = 0; i < on.size() && i < off.size(); ++i) {
            compared += 1;
            if (on[i].ok != off[i].ok || on[i].host != off[i].host || on[i].error != off[i].error) {
                lift_test::failf(__FILE__, __LINE__,
                                 "正解析缓存开 / 关两档的结论不同：%s\n"
                                 "  cache=on : ok=%d host=\"%s\" error=\"%s\"\n"
                                 "  cache=off: ok=%d host=\"%s\" error=\"%s\"",
                                 off[i].label.c_str(), on[i].ok ? 1 : 0, on[i].host.c_str(),
                                 on[i].error.c_str(), off[i].ok ? 1 : 0, off[i].host.c_str(),
                                 off[i].error.c_str());
            }
        }
        LIFT_CHECK(compared == on.size());
        // 关档恒不查正表（⛔ 不是两档都开）：关档那一档的命中增量必须是 0
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.m.vfs().pathResolveStats().positive_hits -
                                                    st_on.positive_hits),
                          0);

        // ---- ② 写后读（这条用例的变异判据）----
        f.m.vfs().setPositiveCacheEnabled(true);
        const char* kRt = "C:\\lift-game\\pidx\\rt\\new.dat";  // 父目录安装树里没有（相对 guest 根）
        std::error_code wec;
        std::string host;
        std::string why;
        f.m.vfs().invalidatePathCache();
        LIFT_CHECK(!f.m.vfs().resolve(kRt, &host, &why, /*must_exist=*/true, /*resolve_case=*/true));
        LIFT_CHECK(why.rfind("[notdir]", 0) == 0);  // 父目录都没有 ⇒ 中间段缺失
        // 在**影子**里创建（父目录按需创建）：这就是写覆盖层的失效点（`shadowPathForSegments`
        // 建出目录时 + `createFile` 新建文件时各一次）
        const std::uint32_t hfile =
            f.call("CreateFileA", {f.cstr(kRt), kGenericWrite, 0u, 0u, kCreateAlways, 0x80u, 0u});
        LIFT_CHECK_NE_U32(hfile, kInvalidHandleValue);
        LIFT_CHECK_EQ_U32(f.call("CloseHandle", {hfile}), 1u);
        host.clear();
        why.clear();
        LIFT_CHECK(f.m.vfs().resolve(kRt, &host, &why, /*must_exist=*/true, /*resolve_case=*/true));
        LIFT_CHECK(f.m.vfs().isWriteOverlayPath(host));            // 落在影子里（⛔ 不是安装树）
        LIFT_CHECK(fs::exists(pathFromUtf8(host), wec));           // 宿主上真的有
        // 再解析一次 ⇒ 这一次走**正表**（这条正条目是"删掉之后必须作废"的那一条）
        std::string host2;
        std::string why2;
        LIFT_CHECK(f.m.vfs().resolve(kRt, &host2, &why2, /*must_exist=*/true, /*resolve_case=*/true));
        LIFT_CHECK(host2 == host);
        const std::uint64_t hits_before = f.m.vfs().pathResolveStats().positive_hits;
        LIFT_CHECK(f.m.vfs().resolve(kRt, &host2, &why2, /*must_exist=*/true, /*resolve_case=*/true));
        LIFT_CHECK(f.m.vfs().pathResolveStats().positive_hits > hits_before);  // 真的从正表拿的
        // 删除 ⇒ 必须换代 ⇒ 再解析失败（正表里那条宿主路径不许再答一次）
        LIFT_CHECK_EQ_U32(f.call("DeleteFileA", {f.cstr(kRt)}), 1u);
        host.clear();
        why.clear();
        LIFT_CHECK(!f.m.vfs().resolve(kRt, &host, &why, /*must_exist=*/true, /*resolve_case=*/true));
        LIFT_CHECK(why.rfind("[notdir]", 0) == 0);
        // 还原默认档
        f.m.vfs().setPositiveCacheEnabled(true);
        f.m.vfs().setDirIndexEnabled(true);
        f.m.vfs().clearDirIndex();
        std::printf("[case] vfs-resolve-cache-parity: 同一张 %zu 条探针表 × 4 组合，每条解析两次"
                    "（第二次命中正表，hits=%llu）；正表开 / 关两档 ok / host / error 逐字节相同；"
                    "写后读：影子新建 ⇒ 再解析成功、删除 ⇒ 再解析失败\n",
                    sizeof(kPathProbes) / sizeof(kPathProbes[0]),
                    static_cast<unsigned long long>(st_on.positive_hits));
    }

    std::printf("[case] tmp = %s\n", game.c_str());
    return finish("file-io");
}
