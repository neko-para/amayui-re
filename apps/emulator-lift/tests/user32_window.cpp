// emulator-lift · user32 窗口 / 消息泵端到端（P0 / B1+B6；pure）
//
// 判据：guest 调 RegisterClassExA → CreateWindowExA → SendMessageA / PostMessageA / PeekMessageA /
//       DispatchMessageA，WndProc 真的被调、消息真的被记录、返回值/栈平衡正确。
// ★ 这是 P0 的"完整消息泵"夹具；不需要游戏 / 资产。
//
// ★ 2C-A（2026-12-10）：执行面从解释器 `Machine::run` 改为**直调 shim**
//   （`BareFixture::invoke`）。原夹具的几段 guest 程序都是**直线调用序列**
//   （push 参数 → call 桩 → 存 eax），没有任何分支 ⇒ 逐条改成 `call(...)` 即可，
//   断言一条没删；`DispatchMessageA` / `CreateWindowExA` / `SendMessageA` / `ShowWindow` 的
//   guest WndProc 由 `GuestCallStack` 回调帧 + 宿主替身收口（与 gdi / message-pump 同形）。
//   **删掉的只有解释器执行面**：`placeCode` / `placeCode`+`run` / `RunOptions` / `RunResult`
//   与"每段代码必须放不同 EA（块缓存不失效）"那几条注释。
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

#include "check.h"
#include "core/cp932.h"
#include "fake_x86.h"
#include "core/region.h"
#include "win32-shim/register.h"

namespace {

// WndProc 的 EA：只作窗口类的身份（它由宿主替身代替执行，⛔ 不跑机器码）。
constexpr std::uint32_t kProc = 0x00401100u;
constexpr std::uint32_t kClass = 0x00402000u;
constexpr std::uint32_t kClassName = 0x00402100u;
constexpr std::uint32_t kTitle = 0x00402140u;
constexpr std::uint32_t kMsgSlot = 0x00403000u;
constexpr std::uint32_t kCreateSeen = 0x00403004u;
constexpr std::uint32_t kShowSeen = 0x00403008u;
constexpr std::uint32_t kShowResult = 0x0040300Cu;
constexpr std::uint32_t kResult = 0x00403010u;
constexpr std::uint32_t kPeekResult = 0x00403018u;
constexpr std::uint32_t kHwndSlot = 0x00403014u;
constexpr std::uint32_t kMsg = 0x00403020u;

// 第二阶段（M2 输入 / 光标 / 监控器 / 系统参数 / 菜单族）用的落点
constexpr std::uint32_t kPoint = 0x00403100u;        // POINT (8)
constexpr std::uint32_t kMonitorInfo = 0x00403140u;  // MONITORINFO (40)
constexpr std::uint32_t kSpiOut = 0x00403180u;       // BOOL (4)
constexpr std::uint32_t kRes2 = 0x00403200u;         // 结果槽（0x80 = 32 个 dword）
constexpr std::uint32_t kCursorFile = 0x00402180u;   // "mouse.cur"

// 第三阶段（M2 · P4：GDI region + 窗口无效区）用的落点。
constexpr std::uint32_t kRes3 = 0x00406000u;        // 结果槽（0x100 = 64 个 dword）
constexpr std::uint32_t kRect1 = 0x00406100u;       // RECT 输出（GetRgnBox）
constexpr std::uint32_t kRect2 = 0x00406110u;       // RECT 输入（InvalidateRect）
constexpr std::uint32_t kRect3 = 0x00406120u;       // RECT 输入（椭圆包围盒）
constexpr std::uint32_t kRect4 = 0x00406130u;       // RECT 输出（无效区包围盒 #1）
constexpr std::uint32_t kRect5 = 0x00406140u;       // RECT 输出（空区域包围盒）
constexpr std::uint32_t kRect6 = 0x00406150u;       // RECT 输出（椭圆包围盒）
constexpr std::uint32_t kRect7 = 0x00406160u;       // RECT 输出（多边形包围盒）
constexpr std::uint32_t kRect8 = 0x00406170u;       // RECT 输出（Validate 之后的无效区）
constexpr std::uint32_t kRect9 = 0x00406180u;       // RECT 输出（整客户区）
constexpr std::uint32_t kPts = 0x004061A0u;         // POINT[6]（L 形多边形）
constexpr std::uint32_t kRgnData = 0x00406200u;     // RGNDATA 缓冲（矩形区域）
constexpr std::uint32_t kRgnData2 = 0x00406300u;    // RGNDATA 缓冲（多边形区域：2 个 RECT）
constexpr std::uint32_t kHrgnA = 0x00406400u;       // HRGN 槽（矩形 0,0,10,10）
constexpr std::uint32_t kHrgnB = 0x00406404u;       // HRGN 槽（矩形 5,0,15,10）
constexpr std::uint32_t kHrgnDst = 0x00406408u;     // HRGN 槽（CombineRgn 的目标）
constexpr std::uint32_t kHrgnUpd = 0x0040640Cu;     // HRGN 槽（GetUpdateRgn 的目标）
constexpr std::uint32_t kHrgnUpd2 = 0x00406410u;    // HRGN 槽（第二次 GetUpdateRgn）
constexpr std::uint32_t kHrgnEmpty = 0x00406414u;   // HRGN 槽（空矩形）
constexpr std::uint32_t kHrgnEllipse = 0x00406418u; // HRGN 槽（椭圆）
constexpr std::uint32_t kHrgnPoly = 0x0040641Cu;    // HRGN 槽（多边形）

// 第四阶段：MessageBoxA 的 caption / text 必须按 **CP932 → UTF-8** 进日志。
constexpr std::uint32_t kMBCaption = 0x00407100u;    // CP932 字节的 caption（NUL 结尾）
constexpr std::uint32_t kMBText = 0x00407200u;       // CP932 字节的 text（NUL 结尾）
constexpr std::uint32_t kMBResult = 0x00407300u;     // 返回值槽

// 第七阶段：7 个动态 `GetProcAddress` 未登记名。
constexpr std::uint32_t kStubBase = 0x7FF80000u;  // 逐个 shim 的确定性桩 EA（GetProcAddress 要它）
constexpr std::uint32_t kDynScratch = 0x0040A000u;
constexpr std::uint32_t kDynText = kDynScratch + 0x100u;      // MessageBoxW 的 UTF-16 正文
constexpr std::uint32_t kDynCaption = kDynScratch + 0x200u;   // MessageBoxW 的 UTF-16 标题
constexpr std::uint32_t kDynOutA = kDynScratch + 0x300u;      // LoadTypeLib 的 ITypeLib**
constexpr std::uint32_t kDynOutB = kDynScratch + 0x310u;      // LoadRegTypeLib 的 ITypeLib**
constexpr std::uint32_t kDynGuid = kDynScratch + 0x320u;      // LoadRegTypeLib 的 GUID
constexpr std::uint32_t kDynUoiBuf = kDynScratch + 0x340u;    // GetUserObjectInformationW 的出参缓冲
constexpr std::uint32_t kDynUoiLen = kDynScratch + 0x360u;    // GetUserObjectInformationW 的 lpnLengthNeeded
constexpr std::uint32_t kDynLibName = kDynScratch + 0x3C0u;   // LoadTypeLib 的 UTF-16 路径

// 第六阶段的落点（0x40B000+）。
constexpr std::uint32_t kRes6 = 0x0040B000u;    // 结果槽（0x100 = 64 个 dword）
constexpr std::uint32_t kMsg6A = 0x0040B100u;   // MSG（28 字节）
constexpr std::uint32_t kMsg6B = 0x0040B140u;
constexpr std::uint32_t kMsg6C = 0x0040B180u;
constexpr std::uint32_t kMsg6D = 0x0040B1C0u;
constexpr std::uint32_t kMsg6E = 0x0040B200u;
constexpr std::uint32_t kMsg6F = 0x0040B240u;
constexpr std::uint32_t kHwnd2Slot = 0x0040B280u;  // 第二个窗口的 HWND

// ---- 直调 harness -------------------------------------------------------------------
// 一次 shim 直调 + 收口它在飞时的 guest WndProc（`GuestCallStack` 回调帧；⛔ 不执行机器码）。
// 返回最终 EAX（续延写回的那个值）。
std::uint32_t call(lift_fixture::Bare& f, const char* module, const char* name,
                   std::initializer_list<std::uint32_t> args) {
    f.invoke(module, name, args);
    while (f.cpu.calls != nullptr && f.cpu.calls->active()) {
        const std::uint32_t msg = f.mem.rd32(f.cpu.esp() + 8u);  // WndProc(hwnd,msg,wparam,lparam)
        f.mem.wr32(kMsgSlot, msg);                               // 原 guest WndProc 的记录动作
        if (msg == 1u) f.mem.wr32(kCreateSeen, 1u);              // WM_CREATE
        std::string werr;
        if (!f.resumeCallback(0x1234u, &werr)) {  // 原 guest WndProc：`mov eax,0x1234; ret 16`
            std::fprintf(stderr, "WndProc 替身失败：%s\n", werr.c_str());
            f.ok = false;
        }
    }
    return f.cpu.eax();
}

// 把 C 串 / UTF-16 串写进同一块 scratch（反复覆盖 ⇒ 不需要分配器）
std::uint32_t scratchAscii(lift_fixture::Bare& f, const char* s) {
    std::memcpy(f.mem.host(kDynScratch), s, std::strlen(s) + 1u);
    return kDynScratch;
}
void scratchWide(lift_fixture::Bare& f, std::uint32_t ea, const std::u16string& s) {
    std::memcpy(f.mem.host(ea), s.c_str(), (s.size() + 1u) * 2u);
}

// ★ 全屏（borderless）**建窗同步点**的观察点：只记 `setGuestWindowMode` 的调用序列。
//   `PresentSink` 的其余虚函数都有默认实现（`submitFrame` 是唯一纯虚）⇒ 只实现这两条。
//   ⚠ 新接口必须保持**默认实现**：否则所有既有 fake sink（message_pump / winmm_gate / …）编译不过。
struct CreateModeSink final : public lift::PresentSink {
    std::vector<bool> calls;
    bool submitFrame(const lift::SurfaceArena& /*arena*/, const lift::GuestSurface& /*surface*/,
                     std::string* /*err*/) override {
        return true;
    }
    bool setGuestWindowMode(bool fullscreen) override {
        calls.push_back(fullscreen);
        return true;
    }
};

}  // namespace

// ---- stderr 捕获（只给 `MessageBoxA` 的日志判据用；Windows 走 `_dup/_dup2`，POSIX 走 `dup/dup2`）----
// ★ 为什么要捕获：`MessageBoxA` 的行为里**唯一**新增的、可验收的东西就是那行日志（caption / text
//   的 CP932 → UTF-8 转码）。返回值仍是 IDOK(1)，不捕获就没法把"转码对"变成会红的断言。
namespace {

#ifdef _WIN32
int dupFd(int fd) { return _dup(fd); }
int dup2Fd(int src, int dst) { return _dup2(src, dst); }
int filenoOf(std::FILE* f) { return _fileno(f); }
void closeFd(int fd) { _close(fd); }
#else
int dupFd(int fd) { return ::dup(fd); }
int dup2Fd(int src, int dst) { return ::dup2(src, dst); }
int filenoOf(std::FILE* f) { return ::fileno(f); }
void closeFd(int fd) { ::close(fd); }
#endif

struct StderrCapture {
    std::FILE* tmp = nullptr;
    int saved = -1;
    bool active = false;

    bool begin() {
        tmp = std::tmpfile();
        if (!tmp) return false;
        std::fflush(stderr);
        saved = dupFd(2);
        if (saved < 0) return false;
        if (dup2Fd(filenoOf(tmp), 2) < 0) return false;  // POSIX dup2 成功返回目标 fd（2），不是 0
        active = true;
        return true;
    }
    std::string end() {
        if (!active) return std::string();
        std::fflush(stderr);
        dup2Fd(saved, 2);
        closeFd(saved);
        active = false;
        std::fseek(tmp, 0, SEEK_END);
        const long n = std::ftell(tmp);
        std::fseek(tmp, 0, SEEK_SET);
        std::string out(n > 0 ? static_cast<std::size_t>(n) : 0u, '\0');
        if (n > 0) {
            const std::size_t got = std::fread(&out[0], 1, static_cast<std::size_t>(n), tmp);
            out.resize(got);
        }
        std::fclose(tmp);
        tmp = nullptr;
        return out;
    }
};

}  // namespace

int main() {
    lift::logSetLevel("info");  // 本夹具断言日志行；默认 warn 会隐藏 Info
    using namespace lift_test;
    lift_fixture::Bare f;
    std::string err;
    g_current_case = "setup";
    LIFT_CHECK(f.ok);
    if (!f.ok) {
        std::fprintf(stderr, "夹具初始化失败：%s\n", f.err.c_str());
        return lift_test::finish("user32-window");
    }
    f.initGuestCalls();  // WndProc 回调（只铺帧，由 call() 的宿主替身收口）
    lift::registerUser32WindowShims(f.shims);
    // ★ M2 输入 / 光标 / 监控器 / 系统参数族 + 菜单族也在本夹具里（各自的断言见第二阶段）。
    lift::registerUser32InputShims(f.shims);
    lift::registerUser32MenuShims(f.shims);
    // ★ P4：imm32!ImmAssociateContext（SCOPE §1「IME 不做」）走 shell32.cpp 的注册入口。
    lift::registerShell32Shims(f.shims);
    // ★ P4：GDI region 七条（CreateRectRgn / CreateEllipticRgnIndirect / CreatePolygonRgn / CombineRgn /
    //   GetRegionData / GetRgnBox / PtInRegion）。它们与 GetUpdateRgn / ValidateRgn 共用 `GdiRegion` 类型。
    lift::registerGdiRegionShims(f.shims);
    // ★ DeleteObject 在 gdi32_object.cpp（P2）：本夹具要验"DeleteObject 能删 region"，所以把它也装上。
    lift::registerGdiObjectShims(f.shims);
    // ★ 动态导入阶段：`LoadLibraryA` / `GetProcAddress` 在 kernel32_process.cpp，
    //   `oleaut32!LoadTypeLib` / `LoadRegTypeLib` 在 quartz_video.cpp 的 oleaut32 段。
    lift::registerProcessShims(f.shims);
    lift::registerQuartzVideoShims(f.shims);

    // 给所有 shim 分配 deterministic 桩地址：`GetProcAddress` 只把**有 stub_ea 的**已登记实现
    // 当"这个模块有这个导出"（`core/shims.cpp` 的 ②）；本夹具不装块缓存，直调走名字 / 桩 EA 都行。
    for (std::uint32_t id = 0; id < f.shims.all().size(); ++id) {
        lift::ShimDef* d = const_cast<lift::ShimDef*>(f.shims.byId(id));
        if (!d || !d->fn) continue;
        d->stub_ea = kStubBase + id * 4u;
    }

    // WNDCLASSEXA：style=0, proc=kProc, lpszClassName=kClassName
    std::vector<std::uint8_t> cls(0x30, 0);
    auto put32 = [&](std::size_t off, std::uint32_t v) {
        for (int i = 0; i < 4; ++i) cls[off + i] = static_cast<std::uint8_t>((v >> (8 * i)) & 0xFF);
    };
    put32(8, kProc);
    put32(40, kClassName);
    LIFT_CHECK(f.placeData(kClass, cls.data(), cls.size()));
    const char cls_name[] = "ARCGameEngine";
    const char title[] = "test";
    LIFT_CHECK(f.placeData(kClassName, cls_name, sizeof(cls_name)));
    LIFT_CHECK(f.placeData(kTitle, title, sizeof(title)));
    const std::uint8_t zeros[0x30] = {};
    LIFT_CHECK(f.placeData(kResult, zeros, sizeof(zeros)));
    LIFT_CHECK(f.placeData(kMsgSlot, zeros, 4));
    LIFT_CHECK(f.placeData(kCreateSeen, zeros, 4));
    LIFT_CHECK(f.placeData(kShowSeen, zeros, 4));
    LIFT_CHECK(f.placeData(kShowResult, zeros, 4));
    LIFT_CHECK(f.placeData(kHwndSlot, zeros, 4));
    LIFT_CHECK(f.placeData(kMsg, zeros, 28));

    // ---- 第一阶段：窗口类 / 创建 / 显示 / 消息（原 guest 程序 = 直线调用序列）----
    f.mem.wr32(kResult, call(f, "user32", "RegisterClassExA", {kClass}));
    f.mem.wr32(kHwndSlot,
               call(f, "user32", "CreateWindowExA",
                    {0u, kClassName, kTitle, 0x90CB0000u, 0u, 0u, 1286u, 764u, 0u, 0u, 0u, 0u}));
    {
        const std::uint32_t h = f.mem.rd32(kHwndSlot);
        f.mem.wr32(kShowResult, call(f, "user32", "ShowWindow", {h, 1u}));
        f.mem.wr32(kShowSeen, f.mem.rd32(kMsgSlot));  // ShowWindow 之后的最近消息（应为 WM_SIZE=5）
        f.mem.wr32(kResult, call(f, "user32", "SendMessageA", {h, 0x0400u, 7u, 0u}));
        call(f, "user32", "PostMessageA", {h, 0x0401u, 9u, 0u});
        f.mem.wr32(kPeekResult, call(f, "user32", "PeekMessageA", {kMsg, 0u, 0u, 0u, 1u}));
        call(f, "user32", "DispatchMessageA", {kMsg});
    }

    g_current_case = "window";
    const std::uint32_t hwnd = f.mem.rd32(kHwndSlot);
    LIFT_CHECK(hwnd != 0);
    lift::HostWindow* w = f.cpu.windows->find(hwnd);
    LIFT_CHECK(w != nullptr);
    if (w) {
        LIFT_CHECK_EQ_I64(w->client_w, 1280);
        LIFT_CHECK_EQ_I64(w->client_h, 720);
    }

    g_current_case = "create-message";
    LIFT_CHECK_EQ_U32(f.mem.rd32(kCreateSeen), 1u);  // WM_CREATE 真的走了一次 WndProc

    g_current_case = "show-size";
    LIFT_CHECK_EQ_U32(f.mem.rd32(kShowSeen), 5u);    // WM_SIZE
    LIFT_CHECK_EQ_U32(f.mem.rd32(kShowResult), 1u);  // WS_VISIBLE 已在 style 里

    g_current_case = "send-message";
    LIFT_CHECK_EQ_U32(f.mem.rd32(kResult), 0x1234u);

    g_current_case = "post-peek-dispatch";
    LIFT_CHECK_EQ_U32(f.mem.rd32(kMsg + 4), 0x0401u);
    LIFT_CHECK_EQ_U32(f.mem.rd32(kMsg + 8), 9u);
    LIFT_CHECK_EQ_U32(f.mem.rd32(kPeekResult), 1u);
    LIFT_CHECK_EQ_U32(f.mem.rd32(kMsgSlot), 0x0401u);

    // =================================================================================
    // 第二阶段：M2 输入 / 光标 / 监控器 / 系统参数 / 菜单族（headless 语义）
    // ★ 每条实现至少一个断言；判据 = "状态真的记了 / 返回值是 Win32 的真值"。
    // =================================================================================
    constexpr std::uint32_t R_SETCUR_OLD1 = 0;
    constexpr std::uint32_t R_SETCUR_OLD2 = 4;
    constexpr std::uint32_t R_SETCURPOS = 8;
    constexpr std::uint32_t R_GETCURPOS = 12;
    constexpr std::uint32_t R_SHOW1 = 16;
    constexpr std::uint32_t R_SHOW2 = 20;
    constexpr std::uint32_t R_SHOW3 = 24;
    constexpr std::uint32_t R_LOADCUR = 28;
    constexpr std::uint32_t R_MON1 = 32;
    constexpr std::uint32_t R_MON2 = 36;
    constexpr std::uint32_t R_MONINFO = 40;
    constexpr std::uint32_t R_SPI_GETFADE = 44;
    constexpr std::uint32_t R_SPI_SETFADE = 48;
    constexpr std::uint32_t R_SPI_EXT = 52;
    constexpr std::uint32_t R_SPI_UNKNOWN = 56;
    constexpr std::uint32_t R_MSGW_EMPTY = 60;
    constexpr std::uint32_t R_MSGW_MSG = 64;
    constexpr std::uint32_t R_MSGW_TIMEOUT = 68;
    constexpr std::uint32_t R_UNHOOK = 72;
    constexpr std::uint32_t R_GETMENU0 = 76;
    constexpr std::uint32_t R_LOADMENU = 80;
    constexpr std::uint32_t R_SETMENU = 84;
    constexpr std::uint32_t R_GETMENU1 = 88;
    constexpr std::uint32_t R_GETSUBMENU = 92;
    constexpr std::uint32_t R_GETSYSMENU = 96;
    constexpr std::uint32_t R_REMOVEMENU = 100;
    constexpr std::uint32_t R_DRAWMENUBAR = 104;
    constexpr std::uint32_t R_DESTROYMENU = 108;
    constexpr std::uint32_t R_SM23 = 112;
    constexpr std::uint32_t R_SM0 = 116;
    constexpr std::uint32_t R_MSGW_QUIT = 120;
    constexpr std::uint32_t R_IMM = 124;

    g_current_case = "families-setup";
    std::vector<std::uint8_t> zero_buf(0x80, 0);
    std::vector<std::uint8_t> mi(40, 0);
    mi[0] = 40;  // MONITORINFO.cbSize = sizeof(MONITORINFO)
    const char cursor_file[] = "mouse.cur";
    LIFT_CHECK(f.placeData(kPoint, zero_buf.data(), 8));
    LIFT_CHECK(f.placeData(kMonitorInfo, mi.data(), mi.size()));
    LIFT_CHECK(f.placeData(kSpiOut, zero_buf.data(), 4));
    LIFT_CHECK(f.placeData(kRes2, zero_buf.data(), zero_buf.size()));
    LIFT_CHECK(f.placeData(kCursorFile, cursor_file, sizeof(cursor_file)));

    auto res = [&](std::uint32_t off) { return f.mem.rd32(kRes2 + off); };

    f.mem.wr32(kRes2 + R_SETCUR_OLD1, call(f, "user32", "SetCursor", {0x00020002u}));
    f.mem.wr32(kRes2 + R_SETCUR_OLD2, call(f, "user32", "SetCursor", {0u}));
    // ---- SetCursorPos / GetCursorPos：虚拟位置真的被改（(320,240)）----
    f.mem.wr32(kRes2 + R_SETCURPOS, call(f, "user32", "SetCursorPos", {320u, 240u}));
    f.mem.wr32(kRes2 + R_GETCURPOS, call(f, "user32", "GetCursorPos", {kPoint}));
    // ---- ShowCursor：显示计数 1 → 2 → 1（返回值是**新**计数，不是布尔）----
    f.mem.wr32(kRes2 + R_SHOW1, call(f, "user32", "ShowCursor", {1u}));
    f.mem.wr32(kRes2 + R_SHOW2, call(f, "user32", "ShowCursor", {1u}));
    f.mem.wr32(kRes2 + R_SHOW3, call(f, "user32", "ShowCursor", {0u}));
    // ---- LoadCursorFromFileA：确定性伪句柄；⛔ 不读 .cur ----
    f.mem.wr32(kRes2 + R_LOADCUR, call(f, "user32", "LoadCursorFromFileA", {kCursorFile}));
    // ---- 监控器：有效窗口 ⇒ 单显示器句柄；DEFAULTTONULL + 无效窗口 ⇒ NULL ----
    f.mem.wr32(kRes2 + R_MON1, call(f, "user32", "MonitorFromWindow", {hwnd, 2u}));
    f.mem.wr32(kRes2 + R_MON2, call(f, "user32", "MonitorFromWindow", {0x0000DEADu, 0u}));
    f.mem.wr32(kRes2 + R_MONINFO, call(f, "user32", "GetMonitorInfoA", {res(R_MON1), kMonitorInfo}));
    // ---- SystemParametersInfoA：三条引擎 action + 一条未建模 ----
    f.mem.wr32(kRes2 + R_SPI_GETFADE,
               call(f, "user32", "SystemParametersInfoA", {0x1014u, 0u, kSpiOut, 0u}));
    f.mem.wr32(kRes2 + R_SPI_SETFADE,
               call(f, "user32", "SystemParametersInfoA", {0x1015u, 0u, 0u, 0u}));
    f.mem.wr32(kRes2 + R_SPI_EXT,
               call(f, "user32", "SystemParametersInfoA", {0x005Cu, 0u, 0u, 0u}));
    f.mem.wr32(kRes2 + R_SPI_UNKNOWN,
               call(f, "user32", "SystemParametersInfoA", {0x1234u, 0u, 0u, 0u}));
    // ---- MsgWaitForMultipleObjects：空队列 + 0ms ⇒ WAIT_TIMEOUT；有消息 ⇒ 0+nCount ----
    f.mem.wr32(kRes2 + R_MSGW_EMPTY,
               call(f, "user32", "MsgWaitForMultipleObjects", {0u, 0u, 0u, 0u, 0x0048u}));
    call(f, "user32", "PostMessageA", {hwnd, 0x0401u, 0u, 0u});
    f.mem.wr32(kRes2 + R_MSGW_MSG,
               call(f, "user32", "MsgWaitForMultipleObjects", {0u, 0u, 0u, 0u, 0x0048u}));
    call(f, "user32", "PeekMessageA", {kMsg, 0u, 0u, 0u, 1u});  // 把刚才那条消息取走（PM_REMOVE）
    f.mem.wr32(kRes2 + R_MSGW_TIMEOUT,
               call(f, "user32", "MsgWaitForMultipleObjects", {0u, 0u, 5u, 0u, 0x0048u}));
    // ---- WM_QUIT 也是队列里的一条消息（peekAt 的队尾虚拟项）⇒ 0ms 等待应立刻返回 0 ----
    call(f, "user32", "PostQuitMessage", {0u});
    f.mem.wr32(kRes2 + R_MSGW_QUIT,
               call(f, "user32", "MsgWaitForMultipleObjects", {0u, 0u, 0u, 0u, 0x0048u}));
    // ---- UnhookWindowsHookEx：本线没有装过钩子 ⇒ TRUE + 日志 ----
    f.mem.wr32(kRes2 + R_UNHOOK, call(f, "user32", "UnhookWindowsHookEx", {0x00001234u}));
    // ---- 菜单族（SCOPE §1 永久 no-op）：GetMenu 反映窗口状态，其余是假句柄 / TRUE ----
    f.mem.wr32(kRes2 + R_GETMENU0, call(f, "user32", "GetMenu", {hwnd}));
    f.mem.wr32(kRes2 + R_LOADMENU, call(f, "user32", "LoadMenuA", {0u, 0u}));
    f.mem.wr32(kRes2 + R_SETMENU, call(f, "user32", "SetMenu", {hwnd, res(R_LOADMENU)}));
    f.mem.wr32(kRes2 + R_GETMENU1, call(f, "user32", "GetMenu", {hwnd}));
    f.mem.wr32(kRes2 + R_GETSUBMENU, call(f, "user32", "GetSubMenu", {0x00010001u, 2u}));
    f.mem.wr32(kRes2 + R_GETSYSMENU, call(f, "user32", "GetSystemMenu", {hwnd, 0u}));
    f.mem.wr32(kRes2 + R_REMOVEMENU, call(f, "user32", "RemoveMenu", {0x00010003u, 0xF030u, 0u}));
    f.mem.wr32(kRes2 + R_DRAWMENUBAR, call(f, "user32", "DrawMenuBar", {hwnd}));
    f.mem.wr32(kRes2 + R_DESTROYMENU, call(f, "user32", "DestroyMenu", {0x00010001u}));
    // ---- GetSystemMetrics（引擎用到的 index：0/1/7/8/23）----
    f.mem.wr32(kRes2 + R_SM23, call(f, "user32", "GetSystemMetrics", {23u}));
    f.mem.wr32(kRes2 + R_SM0, call(f, "user32", "GetSystemMetrics", {0u}));
    // ---- imm32!ImmAssociateContext（hIMC == 0 = 摘除 IME）：真机没有 IME 时也返回 NULL ----
    //   ★ 2026-11-13 用户裁决：**只有 hIMC != 0** 才 trap；启动路径 `0x4BB0C4` 传的就是 NULL，
    //     所以这一臂必须**照跑**（它要是 trap，每次有窗口的 boot 都会停）。
    f.mem.wr32(kRes2 + R_IMM, call(f, "imm32", "ImmAssociateContext", {hwnd, 0u}));

    g_current_case = "families-run";
    LIFT_CHECK(f.ok);
    LIFT_CHECK_EQ_U32(res(R_SETCUR_OLD1), 0u);          // 初值：没有光标
    LIFT_CHECK_EQ_U32(res(R_SETCUR_OLD2), 0x00020002u);  // 返回的是**旧**光标（Win32 语义）

    g_current_case = "cursor";
    LIFT_CHECK_EQ_U32(f.cpu.windows->cursor(), 0u);  // 第二次 SetCursor(0) 之后当前光标是 0
    LIFT_CHECK_EQ_U32(res(R_SETCURPOS), 1u);
    LIFT_CHECK_EQ_U32(res(R_GETCURPOS), 1u);
    LIFT_CHECK_EQ_I64(f.mem.rd32(kPoint), 320);
    LIFT_CHECK_EQ_I64(f.mem.rd32(kPoint + 4), 240);

    g_current_case = "show-cursor";
    LIFT_CHECK_EQ_U32(res(R_SHOW1), 1u);  // 0 + 1
    LIFT_CHECK_EQ_U32(res(R_SHOW2), 2u);  // +1
    LIFT_CHECK_EQ_U32(res(R_SHOW3), 1u);  // -1 ⇒ 返回新计数 1（⛔ 不是 TRUE/FALSE）

    g_current_case = "load-cursor-from-file";
    LIFT_CHECK_EQ_U32(res(R_LOADCUR), 0x00020002u);  // 确定性伪句柄（⛔ 不读 .cur）

    g_current_case = "monitor";
    LIFT_CHECK_EQ_U32(res(R_MON1), 0x00030001u);  // 单显示器句柄
    LIFT_CHECK_EQ_U32(res(R_MON2), 0u);           // DEFAULTTONULL + 无效窗口 ⇒ NULL
    LIFT_CHECK_EQ_U32(res(R_MONINFO), 1u);
    LIFT_CHECK_EQ_I64(f.mem.rd32(kMonitorInfo), 40);  // cbSize 原样保留
    LIFT_CHECK_EQ_I64(f.mem.rd32(kMonitorInfo + 4), 0);
    LIFT_CHECK_EQ_I64(f.mem.rd32(kMonitorInfo + 8), 0);
    LIFT_CHECK_EQ_I64(f.mem.rd32(kMonitorInfo + 12), 1280);
    LIFT_CHECK_EQ_I64(f.mem.rd32(kMonitorInfo + 16), 720);
    LIFT_CHECK_EQ_I64(f.mem.rd32(kMonitorInfo + 20), 0);  // rcWork = 屏幕（没有任务栏）
    LIFT_CHECK_EQ_I64(f.mem.rd32(kMonitorInfo + 28), 1280);
    LIFT_CHECK_EQ_I64(f.mem.rd32(kMonitorInfo + 32), 720);
    LIFT_CHECK_EQ_U32(f.mem.rd32(kMonitorInfo + 36), 1u);  // MONITORINFOF_PRIMARY

    g_current_case = "system-parameters";
    LIFT_CHECK_EQ_U32(res(R_SPI_GETFADE), 1u);
    LIFT_CHECK_EQ_U32(f.mem.rd32(kSpiOut), 0u);  // headless：没有选择淡入动画
    LIFT_CHECK_EQ_U32(res(R_SPI_SETFADE), 1u);
    LIFT_CHECK_EQ_U32(res(R_SPI_EXT), 0u);       // Win9x 专属 ⇒ NT 口径 FALSE
    LIFT_CHECK_EQ_U32(res(R_SPI_UNKNOWN), 0u);   // 未建模 ⇒ Win32 失败值（⛔ 不返回成功）

    g_current_case = "msg-wait";
    LIFT_CHECK_EQ_U32(res(R_MSGW_EMPTY), 0x102u);    // WAIT_TIMEOUT（轮询，无消息）
    LIFT_CHECK_EQ_U32(res(R_MSGW_MSG), 0u);          // WAIT_OBJECT_0 + nCount(0)：有消息
    LIFT_CHECK_EQ_U32(res(R_MSGW_TIMEOUT), 0x102u);  // 有限超时 ⇒ 无事件源 ⇒ WAIT_TIMEOUT
    LIFT_CHECK_EQ_U32(res(R_MSGW_QUIT), 0u);         // WM_QUIT 在队列里 ⇒ 0ms 就可用

    g_current_case = "unhook";
    LIFT_CHECK_EQ_U32(res(R_UNHOOK), 1u);

    g_current_case = "menu";
    LIFT_CHECK_EQ_U32(res(R_GETMENU0), 0u);              // 窗口没有菜单 ⇒ Win32 真值 0
    LIFT_CHECK_EQ_U32(res(R_LOADMENU), 0x00010001u);     // 非空假句柄
    LIFT_CHECK_EQ_U32(res(R_SETMENU), 1u);               // TRUE
    LIFT_CHECK_EQ_U32(res(R_GETMENU1), 0x00010001u);     // 反映 SetMenu 记下的窗口状态
    LIFT_CHECK_EQ_U32(res(R_GETSUBMENU), 0u);            // 假菜单没有子菜单项
    LIFT_CHECK_EQ_U32(res(R_GETSYSMENU), 0x00010003u);   // 非空假系统菜单句柄
    LIFT_CHECK_EQ_U32(res(R_REMOVEMENU), 1u);            // TRUE
    LIFT_CHECK_EQ_U32(res(R_DRAWMENUBAR), 1u);           // TRUE
    LIFT_CHECK_EQ_U32(res(R_DESTROYMENU), 1u);           // TRUE

    g_current_case = "system-metrics";
    LIFT_CHECK_EQ_U32(res(R_SM23), 0u);  // SM_SWAPBUTTON：0 = 没交换
    LIFT_CHECK_EQ_U32(res(R_SM0), 1280u);

    // ★ P4 / SCOPE §1：`hIMC == 0`（摘除 IME）⇒ 返回 NULL（真机没有 IME 时也是这个值），⛔ 不是假成功。
    //   ⚠ `hIMC != 0` 是条件 trap（见文件末尾的 `imm-associate-context-himc-traps`）。
    g_current_case = "imm-associate-context-null";
    LIFT_CHECK_EQ_U32(res(R_IMM), 0u);

    // =================================================================================
    // 第三阶段：M2 · P4 —— GDI region 七条 + 窗口无效区（GetUpdateRgn / ValidateRgn）
    // ★ 判据（plan §5 B7 / §6 P4）：
    //   ① 数据类型真做：矩形 / 椭圆 / 多边形（扫描线）都能 PtInRegion 与 GetRgnBox；
    //   ② CombineRgn 的 AND / OR / DIFF / COPY（+ XOR）各自**语义不同**（DIFF 实现成 AND 会红）；
    //   ③ GetRegionData 的 RGNDATA（头 + 矩形数组）能被解析回**同一个区域**（往返一致）；
    //   ④ PtInRegion 的右 / 下边界**不含**（改成 <= 会红）；
    //   ⑤ `CreateRectRgn` 的空矩形 ⇒ **合法空区域**（句柄非 0、NULLREGION、点永远不在里面）；
    //   ⑥ InvalidateRect 之后 GetUpdateRgn 给出同一块；ValidateRgn / ValidateRect 之后为空。
    // =================================================================================
    constexpr std::uint32_t R_RECT_IN = 0;
    constexpr std::uint32_t R_RECT_IN_MAX = 4;
    constexpr std::uint32_t R_RECT_RIGHT = 8;
    constexpr std::uint32_t R_RECT_BOTTOM = 12;
    constexpr std::uint32_t R_RECT_NEG = 16;
    constexpr std::uint32_t R_RECT_BOXTYPE = 20;
    constexpr std::uint32_t R_EMPTY_BOXTYPE = 28;
    constexpr std::uint32_t R_EMPTY_PT = 32;
    constexpr std::uint32_t R_ELLIPSE_BOXTYPE = 40;
    constexpr std::uint32_t R_ELLIPSE_CENTER = 44;
    constexpr std::uint32_t R_ELLIPSE_CORNER = 48;
    constexpr std::uint32_t R_POLY_BOXTYPE = 56;
    constexpr std::uint32_t R_POLY_IN1 = 60;
    constexpr std::uint32_t R_POLY_IN2 = 64;
    constexpr std::uint32_t R_POLY_OUT = 68;
    constexpr std::uint32_t R_POLY_IN3 = 72;
    constexpr std::uint32_t R_POLY_WINDING = 76;
    constexpr std::uint32_t R_AND_TYPE = 80;
    constexpr std::uint32_t R_AND_IN = 84;
    constexpr std::uint32_t R_AND_OUT = 88;
    constexpr std::uint32_t R_OR_TYPE = 92;
    constexpr std::uint32_t R_OR_LEFT = 96;
    constexpr std::uint32_t R_OR_RIGHT = 100;
    constexpr std::uint32_t R_OR_OUT = 104;
    constexpr std::uint32_t R_DIFF_TYPE = 108;
    constexpr std::uint32_t R_DIFF_IN = 112;
    constexpr std::uint32_t R_DIFF_OUT = 116;
    constexpr std::uint32_t R_COPY_TYPE = 120;
    constexpr std::uint32_t R_COPY_IN = 124;
    constexpr std::uint32_t R_COPY_OUT = 128;
    constexpr std::uint32_t R_XOR_TYPE = 132;
    constexpr std::uint32_t R_XOR_L = 136;
    constexpr std::uint32_t R_XOR_M = 140;
    constexpr std::uint32_t R_XOR_R = 144;
    constexpr std::uint32_t R_DATA_PROBE = 148;
    constexpr std::uint32_t R_DATA_SMALL = 152;
    constexpr std::uint32_t R_DATA_FILL = 156;
    constexpr std::uint32_t R_DATA_POLY_PROBE = 160;
    constexpr std::uint32_t R_DATA_POLY_FILL = 164;
    constexpr std::uint32_t R_UPD_INV = 168;
    constexpr std::uint32_t R_UPD_GET = 172;
    constexpr std::uint32_t R_UPD_BOX = 176;
    constexpr std::uint32_t R_UPD_VALIDATE = 180;
    constexpr std::uint32_t R_UPD_AFTER_GET = 184;
    constexpr std::uint32_t R_UPD_AFTER_BOX = 188;
    constexpr std::uint32_t R_UPD_FULL = 192;
    constexpr std::uint32_t R_UPD_FULL_GET = 196;
    constexpr std::uint32_t R_UPD_FULL_BOX = 200;
    constexpr std::uint32_t R_UPD_CLEAR = 204;
    constexpr std::uint32_t R_UPD_CLEARED = 208;
    constexpr std::uint32_t R_DEL_OK = 212;
    constexpr std::uint32_t R_DEL_PT = 216;

    g_current_case = "region-setup";
    {
        std::vector<std::uint8_t> zero(0x100, 0);
        LIFT_CHECK(f.placeData(kRes3, zero.data(), zero.size()));
        // 每个 GetRgnBox 的 LPRECT 落点都必须先提交（否则 shim 按不可写返回 ERROR）
        const std::uint32_t rect_slots[] = {kRect1, kRect4, kRect5, kRect6, kRect7, kRect8, kRect9};
        for (const std::uint32_t slot : rect_slots) {
            LIFT_CHECK(f.placeData(slot, zero.data(), 16));
        }
        // InvalidateRect 用的矩形：(10,20)-(30,40)（客户区坐标）
        std::vector<std::uint8_t> rc(16, 0);
        const std::int32_t rcv[4] = {10, 20, 30, 40};
        for (int i = 0; i < 4; ++i) {
            for (int k = 0; k < 4; ++k) {
                rc[static_cast<std::size_t>(i) * 4 + static_cast<std::size_t>(k)] =
                    static_cast<std::uint8_t>((static_cast<std::uint32_t>(rcv[i]) >> (8 * k)) & 0xFFu);
            }
        }
        LIFT_CHECK(f.placeData(kRect2, rc.data(), rc.size()));
        // 椭圆包围盒 (0,0)-(20,20)
        std::vector<std::uint8_t> eb(16, 0);
        eb[8] = 20;
        eb[12] = 20;
        LIFT_CHECK(f.placeData(kRect3, eb.data(), eb.size()));
        // L 形多边形：(0,0) (10,0) (10,5) (5,5) (5,10) (0,10)
        const std::int32_t pts[12] = {0, 0, 10, 0, 10, 5, 5, 5, 5, 10, 0, 10};
        std::vector<std::uint8_t> pb(48, 0);
        for (int i = 0; i < 12; ++i) {
            for (int k = 0; k < 4; ++k) {
                pb[static_cast<std::size_t>(i) * 4 + static_cast<std::size_t>(k)] =
                    static_cast<std::uint8_t>((static_cast<std::uint32_t>(pts[i]) >> (8 * k)) & 0xFFu);
            }
        }
        LIFT_CHECK(f.placeData(kPts, pb.data(), pb.size()));
        std::vector<std::uint8_t> nulldata(0x100, 0);
        LIFT_CHECK(f.placeData(kRgnData, nulldata.data(), nulldata.size()));
        LIFT_CHECK(f.placeData(kRgnData2, nulldata.data(), nulldata.size()));
        std::vector<std::uint8_t> handles(0x20, 0);
        LIFT_CHECK(f.placeData(kHrgnA, handles.data(), handles.size()));
    }

    auto ptIn = [&](std::uint32_t hrgn_slot, std::int32_t x, std::int32_t y, std::uint32_t out) {
        const std::uint32_t h = f.mem.rd32(hrgn_slot);
        f.mem.wr32(kRes3 + out, call(f, "gdi32", "PtInRegion",
                                     {h, static_cast<std::uint32_t>(x), static_cast<std::uint32_t>(y)}));
    };
    auto createRect = [&](std::int32_t l, std::int32_t t, std::int32_t r, std::int32_t b,
                          std::uint32_t slot) {
        f.mem.wr32(slot, call(f, "gdi32", "CreateRectRgn",
                              {static_cast<std::uint32_t>(l), static_cast<std::uint32_t>(t),
                               static_cast<std::uint32_t>(r), static_cast<std::uint32_t>(b)}));
    };
    auto getBox = [&](std::uint32_t hrgn_slot, std::uint32_t rect_ea, std::uint32_t out) {
        f.mem.wr32(kRes3 + out,
                   call(f, "gdi32", "GetRgnBox", {f.mem.rd32(hrgn_slot), rect_ea}));
    };

    // ---- ① 矩形 (0,0)-(10,10)：内部 / 最大内部点 / 右边界 / 下边界 / 负坐标 ----
    createRect(0, 0, 10, 10, kHrgnA);
    ptIn(kHrgnA, 0, 0, R_RECT_IN);
    ptIn(kHrgnA, 9, 9, R_RECT_IN_MAX);
    ptIn(kHrgnA, 10, 5, R_RECT_RIGHT);
    ptIn(kHrgnA, 5, 10, R_RECT_BOTTOM);
    ptIn(kHrgnA, -1, 5, R_RECT_NEG);
    getBox(kHrgnA, kRect1, R_RECT_BOXTYPE);

    // ---- ② 空矩形（x1 == x2）：仍然是**合法区域**（句柄非 0、NULLREGION）----
    createRect(5, 5, 5, 9, kHrgnEmpty);
    getBox(kHrgnEmpty, kRect5, R_EMPTY_BOXTYPE);
    ptIn(kHrgnEmpty, 5, 6, R_EMPTY_PT);

    // ---- ③ 椭圆：包围盒 (0,0)-(20,20) ----
    f.mem.wr32(kHrgnEllipse, call(f, "gdi32", "CreateEllipticRgnIndirect", {kRect3}));
    getBox(kHrgnEllipse, kRect6, R_ELLIPSE_BOXTYPE);
    ptIn(kHrgnEllipse, 10, 10, R_ELLIPSE_CENTER);
    ptIn(kHrgnEllipse, 0, 0, R_ELLIPSE_CORNER);

    // ---- ④ 多边形（L 形，ALTERNATE 奇偶扫描线）：内点 / 缺口 / WINDING 明确失败 ----
    f.mem.wr32(kHrgnPoly, call(f, "gdi32", "CreatePolygonRgn", {kPts, 6u, 1u}));
    getBox(kHrgnPoly, kRect7, R_POLY_BOXTYPE);
    ptIn(kHrgnPoly, 2, 2, R_POLY_IN1);
    ptIn(kHrgnPoly, 7, 2, R_POLY_IN2);
    ptIn(kHrgnPoly, 7, 7, R_POLY_OUT);
    ptIn(kHrgnPoly, 2, 7, R_POLY_IN3);
    // WINDING（未实现 ⇒ NULL）
    f.mem.wr32(kRes3 + R_POLY_WINDING, call(f, "gdi32", "CreatePolygonRgn", {kPts, 6u, 2u}));

    // ---- ⑤ CombineRgn：A=(0,0,10,10)（① 已建）· B=(5,0,15,10) ----
    createRect(5, 0, 15, 10, kHrgnB);
    struct CombineCase {
        std::int32_t mode;
        std::uint32_t type_out;
        std::int32_t in_x, in_y;
        std::uint32_t in_out;
        std::int32_t out_x, out_y;
        std::uint32_t out_out;
        std::int32_t extra_x, extra_y;  // < 0 ⇒ 不用
        std::uint32_t extra_out;
    };
    const CombineCase cases[] = {
        {1, R_AND_TYPE, 7, 5, R_AND_IN, 2, 5, R_AND_OUT, -1, -1, 0},      // RGN_AND
        {2, R_OR_TYPE, 2, 5, R_OR_LEFT, 20, 5, R_OR_OUT, 12, 5, R_OR_RIGHT},  // RGN_OR
        {4, R_DIFF_TYPE, 2, 5, R_DIFF_IN, 7, 5, R_DIFF_OUT, -1, -1, 0},   // RGN_DIFF
        {5, R_COPY_TYPE, 5, 5, R_COPY_IN, 15, 5, R_COPY_OUT, -1, -1, 0},  // RGN_COPY
        {3, R_XOR_TYPE, 2, 5, R_XOR_L, 7, 5, R_XOR_M, 12, 5, R_XOR_R},    // RGN_XOR
    };
    for (const CombineCase& cc : cases) {
        createRect(100, 100, 101, 101, kHrgnDst);  // 目标区域（内容会被 combine 覆盖）
        f.mem.wr32(kRes3 + cc.type_out,
                   call(f, "gdi32", "CombineRgn",
                        {f.mem.rd32(kHrgnDst), f.mem.rd32(kHrgnA), f.mem.rd32(kHrgnB),
                         static_cast<std::uint32_t>(cc.mode)}));
        ptIn(kHrgnDst, cc.in_x, cc.in_y, cc.in_out);
        ptIn(kHrgnDst, cc.out_x, cc.out_y, cc.out_out);
        if (cc.extra_x >= 0) ptIn(kHrgnDst, cc.extra_x, cc.extra_y, cc.extra_out);
    }

    // ---- ⑥ GetRegionData：需要字节数 / 缓冲不足 / 写成功（矩形与多边形各一次）----
    f.mem.wr32(kRes3 + R_DATA_PROBE, call(f, "gdi32", "GetRegionData", {f.mem.rd32(kHrgnA), 0u, 0u}));
    f.mem.wr32(kRes3 + R_DATA_SMALL,
               call(f, "gdi32", "GetRegionData", {f.mem.rd32(kHrgnA), 16u, kRgnData}));
    f.mem.wr32(kRes3 + R_DATA_FILL,
               call(f, "gdi32", "GetRegionData", {f.mem.rd32(kHrgnA), 80u, kRgnData}));
    f.mem.wr32(kRes3 + R_DATA_POLY_PROBE,
               call(f, "gdi32", "GetRegionData", {f.mem.rd32(kHrgnPoly), 0u, 0u}));
    f.mem.wr32(kRes3 + R_DATA_POLY_FILL,
               call(f, "gdi32", "GetRegionData", {f.mem.rd32(kHrgnPoly), 96u, kRgnData2}));

    // ---- ⑦ 窗口无效区：InvalidateRect → GetUpdateRgn 是同一块；ValidateRgn 之后为空 ----
    createRect(0, 0, 0, 0, kHrgnUpd);
    createRect(0, 0, 0, 0, kHrgnUpd2);
    f.mem.wr32(kRes3 + R_UPD_INV, call(f, "user32", "InvalidateRect", {hwnd, kRect2, 1u}));
    f.mem.wr32(kRes3 + R_UPD_GET,
               call(f, "user32", "GetUpdateRgn", {hwnd, f.mem.rd32(kHrgnUpd), 0u}));
    getBox(kHrgnUpd, kRect4, R_UPD_BOX);
    f.mem.wr32(kRes3 + R_UPD_VALIDATE,
               call(f, "user32", "ValidateRgn", {hwnd, f.mem.rd32(kHrgnUpd)}));
    f.mem.wr32(kRes3 + R_UPD_AFTER_GET,
               call(f, "user32", "GetUpdateRgn", {hwnd, f.mem.rd32(kHrgnUpd2), 0u}));
    getBox(kHrgnUpd2, kRect8, R_UPD_AFTER_BOX);
    // NULL 矩形 ⇒ 整个客户区（1280×720）
    f.mem.wr32(kRes3 + R_UPD_FULL, call(f, "user32", "InvalidateRect", {hwnd, 0u, 0u}));
    f.mem.wr32(kRes3 + R_UPD_FULL_GET,
               call(f, "user32", "GetUpdateRgn", {hwnd, f.mem.rd32(kHrgnUpd), 0u}));
    getBox(kHrgnUpd, kRect9, R_UPD_FULL_BOX);
    // ValidateRect(NULL) ⇒ 整窗有效
    f.mem.wr32(kRes3 + R_UPD_CLEAR, call(f, "user32", "ValidateRect", {hwnd, 0u}));
    f.mem.wr32(kRes3 + R_UPD_CLEARED,
               call(f, "user32", "GetUpdateRgn", {hwnd, f.mem.rd32(kHrgnUpd2), 0u}));

    // ---- ⑧ DeleteObject 能删 region；删完 PtInRegion 按无效句柄返回 FALSE ----
    f.mem.wr32(kRes3 + R_DEL_OK, call(f, "gdi32", "DeleteObject", {f.mem.rd32(kHrgnA)}));
    ptIn(kHrgnA, 5, 5, R_DEL_PT);

    g_current_case = "region-run";
    LIFT_CHECK(f.ok);

    auto res3 = [&](std::uint32_t off) { return f.mem.rd32(kRes3 + off); };
    auto rectField = [&](std::uint32_t ea, int index) {
        return static_cast<std::int32_t>(f.mem.rd32(ea + static_cast<std::uint32_t>(index) * 4u));
    };

    g_current_case = "region-rect";
    const std::uint32_t hrgn_a = f.mem.rd32(kHrgnA);
    LIFT_CHECK_EQ_U32(res3(R_RECT_IN), 1u);
    LIFT_CHECK_EQ_U32(res3(R_RECT_IN_MAX), 1u);  // (9,9) 是**最后一个**内部像素
    LIFT_CHECK_EQ_U32(res3(R_RECT_RIGHT), 0u);   // ★ 右边界不含：(10,5) 不在区域里
    LIFT_CHECK_EQ_U32(res3(R_RECT_BOTTOM), 0u);  // ★ 下边界不含：(5,10) 不在区域里
    LIFT_CHECK_EQ_U32(res3(R_RECT_NEG), 0u);
    LIFT_CHECK_EQ_U32(res3(R_RECT_BOXTYPE), 2u);  // SIMPLEREGION
    LIFT_CHECK_EQ_I64(rectField(kRect1, 0), 0);   // 包围盒 = 创建时的矩形
    LIFT_CHECK_EQ_I64(rectField(kRect1, 1), 0);
    LIFT_CHECK_EQ_I64(rectField(kRect1, 2), 10);
    LIFT_CHECK_EQ_I64(rectField(kRect1, 3), 10);

    g_current_case = "region-empty-rect";
    LIFT_CHECK(f.mem.rd32(kHrgnEmpty) != 0u);   // ★ 空矩形**也是**一个句柄（不是"没创建"）
    LIFT_CHECK_EQ_U32(res3(R_EMPTY_BOXTYPE), 1u);  // NULLREGION
    LIFT_CHECK_EQ_U32(res3(R_EMPTY_PT), 0u);       // 空区域里没有点
    LIFT_CHECK_EQ_I64(rectField(kRect5, 0), 0);    // 空区域包围盒 (0,0,0,0)
    LIFT_CHECK_EQ_I64(rectField(kRect5, 2), 0);
    LIFT_CHECK_EQ_I64(rectField(kRect5, 3), 0);

    g_current_case = "region-ellipse";
    LIFT_CHECK(f.mem.rd32(kHrgnEllipse) != 0u);
    LIFT_CHECK_EQ_U32(res3(R_ELLIPSE_BOXTYPE), 3u);  // COMPLEXREGION（多行）
    LIFT_CHECK_EQ_U32(res3(R_ELLIPSE_CENTER), 1u);   // 圆心在区域内
    LIFT_CHECK_EQ_U32(res3(R_ELLIPSE_CORNER), 0u);   // 包围盒角不在内切椭圆里
    LIFT_CHECK_EQ_I64(rectField(kRect6, 2), 20);     // 内切椭圆正好撑满包围盒
    LIFT_CHECK_EQ_I64(rectField(kRect6, 3), 20);

    g_current_case = "region-polygon";
    LIFT_CHECK(f.mem.rd32(kHrgnPoly) != 0u);
    LIFT_CHECK_EQ_U32(res3(R_POLY_BOXTYPE), 3u);  // L 形 = 两个矩形 ⇒ COMPLEXREGION
    LIFT_CHECK_EQ_U32(res3(R_POLY_IN1), 1u);      // (2,2) 左竖条
    LIFT_CHECK_EQ_U32(res3(R_POLY_IN2), 1u);      // (7,2) 上横条
    LIFT_CHECK_EQ_U32(res3(R_POLY_OUT), 0u);      // (7,7) 缺口
    LIFT_CHECK_EQ_U32(res3(R_POLY_IN3), 1u);      // (2,7) 左竖条
    LIFT_CHECK_EQ_I64(rectField(kRect7, 2), 10);  // 顶点范围 = (0,0)-(10,10)
    LIFT_CHECK_EQ_I64(rectField(kRect7, 3), 10);

    g_current_case = "region-polygon-winding";
    // ★ 未实现形态必须**响亮**：WINDING 返回 NULL（日志在 stderr），⛔ 不拿 ALTERNATE 冒充。
    LIFT_CHECK_EQ_U32(res3(R_POLY_WINDING), 0u);

    g_current_case = "combine-and";
    LIFT_CHECK_EQ_U32(res3(R_AND_TYPE), 2u);  // [5,10)×[0,10) 一个矩形
    LIFT_CHECK_EQ_U32(res3(R_AND_IN), 1u);
    LIFT_CHECK_EQ_U32(res3(R_AND_OUT), 0u);

    g_current_case = "combine-or";
    LIFT_CHECK_EQ_U32(res3(R_OR_TYPE), 2u);  // [0,15)×[0,10) 一个矩形
    LIFT_CHECK_EQ_U32(res3(R_OR_LEFT), 1u);
    LIFT_CHECK_EQ_U32(res3(R_OR_RIGHT), 1u);
    LIFT_CHECK_EQ_U32(res3(R_OR_OUT), 0u);

    g_current_case = "combine-diff";
    // ★ RGN_DIFF = src1 − src2：只有 A 的左半。把 DIFF 实现成 AND 时 R_DIFF_IN 会变 0（红）。
    LIFT_CHECK_EQ_U32(res3(R_DIFF_TYPE), 2u);
    LIFT_CHECK_EQ_U32(res3(R_DIFF_IN), 1u);
    LIFT_CHECK_EQ_U32(res3(R_DIFF_OUT), 0u);

    g_current_case = "combine-copy";
    LIFT_CHECK_EQ_U32(res3(R_COPY_TYPE), 2u);  // 目标被 src1 整体替换（原来那块 100,100 没了）
    LIFT_CHECK_EQ_U32(res3(R_COPY_IN), 1u);
    LIFT_CHECK_EQ_U32(res3(R_COPY_OUT), 0u);

    g_current_case = "combine-xor";
    // ★ RGN_XOR = 对称差：A∪B − A∩B ⇒ 两块（[0,5) 与 [10,15)）⇒ COMPLEXREGION
    LIFT_CHECK_EQ_U32(res3(R_XOR_TYPE), 3u);
    LIFT_CHECK_EQ_U32(res3(R_XOR_L), 1u);
    LIFT_CHECK_EQ_U32(res3(R_XOR_M), 0u);  // 交集里 ⇒ 不属于对称差
    LIFT_CHECK_EQ_U32(res3(R_XOR_R), 1u);

    g_current_case = "region-data";
    LIFT_CHECK_EQ_U32(res3(R_DATA_PROBE), 48u);  // 32 字节头 + 1 个 RECT
    LIFT_CHECK_EQ_U32(res3(R_DATA_SMALL), 48u);  // 缓冲不足 ⇒ 返回所需字节数（不是 1）
    LIFT_CHECK_EQ_U32(res3(R_DATA_FILL), 1u);    // 缓冲够 ⇒ 返回非零
    LIFT_CHECK_EQ_U32(f.mem.rd32(kRgnData), 48u);      // dwSize
    LIFT_CHECK_EQ_U32(f.mem.rd32(kRgnData + 4), 1u);   // iType = RDH_RECTANGLES
    LIFT_CHECK_EQ_I64(static_cast<std::int32_t>(f.mem.rd32(kRgnData + 8)), 0);   // rcBound
    LIFT_CHECK_EQ_I64(static_cast<std::int32_t>(f.mem.rd32(kRgnData + 12)), 0);
    LIFT_CHECK_EQ_I64(static_cast<std::int32_t>(f.mem.rd32(kRgnData + 16)), 10);
    LIFT_CHECK_EQ_I64(static_cast<std::int32_t>(f.mem.rd32(kRgnData + 20)), 10);
    LIFT_CHECK_EQ_I64(static_cast<std::int32_t>(f.mem.rd32(kRgnData + 32)), 0);  // RECT[0]
    LIFT_CHECK_EQ_I64(static_cast<std::int32_t>(f.mem.rd32(kRgnData + 40)), 10);
    LIFT_CHECK_EQ_I64(static_cast<std::int32_t>(f.mem.rd32(kRgnData + 44)), 10);

    g_current_case = "region-data-roundtrip";
    {
        // ① 矩形区域：GetRegionData 的字节 → 解析回区域，必须**逐矩形相同**
        std::uint8_t buf[48] = {};
        f.mem.readBytes(kRgnData, buf, sizeof(buf));
        lift::GdiRegion back;
        LIFT_CHECK(lift::GdiRegion::parseRegionData(buf, sizeof(buf), &back));
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(back.size()), 1u);
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(back.type()), 2u);
        LIFT_CHECK(back.contains(0, 0));
        LIFT_CHECK(back.contains(9, 9));
        LIFT_CHECK(!back.contains(10, 5));
        LIFT_CHECK(!back.contains(5, 10));
        // ② 多边形区域：往返后与原对象**完全相等**（同一份规范化矩形表）
        const std::uint32_t hpoly = f.mem.rd32(kHrgnPoly);
        const lift::HandleEntry* entry = f.handles.get(hpoly);
        LIFT_CHECK(entry != nullptr && entry->kind == lift::HandleKind::GdiRegion);
        const std::uint32_t poly_bytes = res3(R_DATA_POLY_PROBE);
        LIFT_CHECK_EQ_U32(poly_bytes, 64u);  // 32 + 2×16
        LIFT_CHECK_EQ_U32(res3(R_DATA_POLY_FILL), 1u);
        std::uint8_t pbuf[64] = {};
        f.mem.readBytes(kRgnData2, pbuf, sizeof(pbuf));
        lift::GdiRegion pback;
        LIFT_CHECK(lift::GdiRegion::parseRegionData(pbuf, sizeof(pbuf), &pback));
        if (entry != nullptr && entry->payload != nullptr) {
            const auto* orig = static_cast<const lift::GdiRegion*>(entry->payload);
            LIFT_CHECK(pback == *orig);  // ★ 往返一致（矩形表逐项相等）
            LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(pback.size()), 2u);
        }
        // ③ 不合规的头必须被拒绝（⛔ 不"大概能读就当真"）
        std::uint8_t bad[48] = {};
        f.mem.readBytes(kRgnData, bad, sizeof(bad));
        bad[4] = 0;  // iType = 0（不是 RDH_RECTANGLES）
        lift::GdiRegion junk;
        LIFT_CHECK(!lift::GdiRegion::parseRegionData(bad, sizeof(bad), &junk));
    }

    g_current_case = "update-region";
    LIFT_CHECK_EQ_U32(res3(R_UPD_INV), 1u);
    LIFT_CHECK_EQ_U32(res3(R_UPD_GET), 2u);  // SIMPLEREGION：InvalidateRect 的那一块
    LIFT_CHECK_EQ_U32(res3(R_UPD_BOX), 2u);
    LIFT_CHECK_EQ_I64(rectField(kRect4, 0), 10);  // 与 InvalidateRect 的矩形**完全相同**
    LIFT_CHECK_EQ_I64(rectField(kRect4, 1), 20);
    LIFT_CHECK_EQ_I64(rectField(kRect4, 2), 30);
    LIFT_CHECK_EQ_I64(rectField(kRect4, 3), 40);

    g_current_case = "update-region-validated";
    LIFT_CHECK_EQ_U32(res3(R_UPD_VALIDATE), 1u);
    LIFT_CHECK_EQ_U32(res3(R_UPD_AFTER_GET), 1u);  // ★ ValidateRgn 之后 ⇒ NULLREGION
    LIFT_CHECK_EQ_U32(res3(R_UPD_AFTER_BOX), 1u);
    LIFT_CHECK_EQ_I64(rectField(kRect8, 0), 0);  // 空区域包围盒 (0,0,0,0)
    LIFT_CHECK_EQ_I64(rectField(kRect8, 2), 0);
    LIFT_CHECK_EQ_I64(rectField(kRect8, 3), 0);

    g_current_case = "update-region-full-client";
    LIFT_CHECK_EQ_U32(res3(R_UPD_FULL), 1u);
    LIFT_CHECK_EQ_U32(res3(R_UPD_FULL_GET), 2u);
    LIFT_CHECK_EQ_U32(res3(R_UPD_FULL_BOX), 2u);
    LIFT_CHECK_EQ_I64(rectField(kRect9, 0), 0);
    LIFT_CHECK_EQ_I64(rectField(kRect9, 2), 1280);  // 整个客户区
    LIFT_CHECK_EQ_I64(rectField(kRect9, 3), 720);
    LIFT_CHECK_EQ_U32(res3(R_UPD_CLEAR), 1u);
    LIFT_CHECK_EQ_U32(res3(R_UPD_CLEARED), 1u);  // ValidateRect(NULL) 之后 ⇒ NULLREGION

    g_current_case = "region-delete";
    LIFT_CHECK_EQ_U32(res3(R_DEL_OK), 1u);        // DeleteObject 认 region
    LIFT_CHECK(f.handles.get(hrgn_a) == nullptr);  // 句柄项已释放
    LIFT_CHECK_EQ_U32(res3(R_DEL_PT), 0u);        // 之后 PtInRegion ⇒ FALSE（无效句柄）

    // =================================================================================
    // 第四阶段：`MessageBoxA` 的 caption / text 必须按 CP932 → UTF-8 进日志。
    // 判据（会红）：
    //   ① 返回值**一字未改**：仍是 IDOK(1)（SCOPE §1 模态 no-op）；
    //   ② 日志里出现**转码后**的真实日文（不是 `?`、不是 CP932 原始字节）；
    //   ③ 正文里的 CRLF 被转义成 `\r\n` ⇒ 一行日志（否则多行日志没法 grep）。
    // ★ CP932 字节由**本仓的码表**编出来（⛔ 不手写编码事实；码表本身由 tests/codepage.cpp 守）。
    // =================================================================================
    g_current_case = "message-box-cp932-log";
    {
        const std::u16string cap_w = u"エラー：DirectSound";
        const std::u16string txt_w = u"DirectSoundが使用できません\r\n音を出力出来ません";
        const std::string cap_bytes = lift::wideToCp932(cap_w);
        const std::string txt_bytes = lift::wideToCp932(txt_w);
        // 含非 ASCII ⇒ 这条用例真的在走 CP932（纯 ASCII 会让"没转码"也蒙混过关）
        auto hasHighByte = [](const std::string& s) {
            for (const char ch : s)
                if ((static_cast<unsigned char>(ch) & 0x80u) != 0) return true;
            return false;
        };
        LIFT_CHECK(hasHighByte(cap_bytes));
        LIFT_CHECK(hasHighByte(txt_bytes));
        // 而且 CP932 是**双字节**：解码后字节数必须与原 UTF-16 码元数不同（窄字符 → 宽字节）
        LIFT_CHECK_NE_U32(static_cast<std::uint32_t>(txt_bytes.size()),
                          static_cast<std::uint32_t>(txt_w.size()));

        std::vector<std::uint8_t> capb(cap_bytes.begin(), cap_bytes.end());
        capb.push_back(0);
        std::vector<std::uint8_t> txtb(txt_bytes.begin(), txt_bytes.end());
        txtb.push_back(0);
        LIFT_CHECK(f.placeData(kMBCaption, capb.data(), capb.size()));
        LIFT_CHECK(f.placeData(kMBText, txtb.data(), txtb.size()));
        const std::uint8_t zeros4[4] = {};
        LIFT_CHECK(f.placeData(kMBResult, zeros4, sizeof(zeros4)));

        StderrCapture cc;
        LIFT_CHECK(cc.begin());
        // 引擎 0x00406D90 的压栈次序：uType, lpCaption, lpText, hWnd
        f.mem.wr32(kMBResult, call(f, "user32", "MessageBoxA", {0x00020004u, kMBText, kMBCaption, 0x41u}));
        const std::string log = cc.end();

        g_current_case = "message-box-cp932-log-run";
        // ★ 把捕获到的那一行**回显**出来：它本身就是这条用例的证据（真机上它是弹给人看的），
        //   ctest 只在失败时显示它，直接跑二进制时能当场看见转码结果。
        std::fputs(log.c_str(), stderr);
        // ① 返回值：0x41 = MB_OKCANCEL | MB_ICONINFORMATION ⇒ 默认键 = OK(1)；headless（没有 sink）
        //     ⇒ 立即返回默认值、不建窗口、不阻塞（`runtime/message_box.h` 的返回值表）。
        LIFT_CHECK_EQ_U32(f.mem.rd32(kMBResult), 1u);
        // ② 转码后的真实文本（UTF-8）+ 原始 type
        const std::string want_caption = std::string("caption=\"") + "エラー：DirectSound" + "\"";
        LIFT_CHECK(log.find(want_caption) != std::string::npos);
        const std::string want_text =
            std::string("text=\"") + "DirectSoundが使用できません\\r\\n音を出力出来ません" + "\"";
        LIFT_CHECK(log.find(want_text) != std::string::npos);
        LIFT_CHECK(log.find("type=0x00000041") != std::string::npos);
        LIFT_CHECK(log.find("⇒ 默认键值 1（窗口档进宿主模态；headless 立即返回）") != std::string::npos);
        LIFT_CHECK(log.find("headless / 没有窗口 sink ⇒ 立即返回默认值 1（⛔ 不弹系统框、不阻塞）") !=
                   std::string::npos);
        // ③ 一行一条：正文里的 CRLF 被转义 ⇒ 日志里没有裸的 CRLF 跑进那行
        LIFT_CHECK(log.find("DirectSoundが使用できません\r\n") == std::string::npos);
    }

    // =================================================================================
    // 第五阶段（2026-11-13 用户裁决）：`imm32!ImmAssociateContext` 的 **hIMC != 0** 是条件 trap。
    // ★ 形态照 `tests/dispatch.cpp` 的 `unimplemented-is-loud`：调用必须**响亮停**
    //   （`unimplemented_calls` 涨 1、`stop_why` = "unimplemented import"、`stop_kind = Trap`）。
    // ★ 修前红：这一臂曾经也是"返回 NULL + 继续跑"（无条件 no-op）⇒ 计数不涨、也没有 trap 现场。
    // ★ 停因详情由 `Machine::run` 从 `cpu.stop_why + shim 名` 拼出；解释器退役后改**捕获 stderr**
    //   （`trapUnimplemented` 现场的第一行就是 `imm32!ImmAssociateContext`）——判据不删。
    // =================================================================================
    g_current_case = "imm-associate-context-himc-traps";
    {
        const std::uint32_t traps_before = f.cpu.shim.unimplemented_calls;
        StderrCapture cc;
        LIFT_CHECK(cc.begin());
        call(f, "imm32", "ImmAssociateContext", {0x00020004u, 0x0000ABCDu});
        const std::string trap_log = cc.end();
        LIFT_CHECK(!f.cpu.running);  // ⛔ 不是"返回 NULL 继续跑"
        LIFT_CHECK(f.cpu.stop_kind == lift::HostStopKind::Trap);
        LIFT_CHECK(std::string(f.cpu.stop_why ? f.cpu.stop_why : "") == "unimplemented import");
        LIFT_CHECK_EQ_U32(f.cpu.shim.unimplemented_calls, traps_before + 1u);
        LIFT_CHECK(trap_log.find("imm32!ImmAssociateContext") != std::string::npos);
    }

    // =================================================================================
    // 第六阶段（2026-11-14，`REQ-01M7ATQ4XWSKPW1CKXAHQKNSA2`）：PeekMessage 过滤语义 + TranslateMessage
    //
    // ① `PeekMessageA` 的 `hWnd` / `wMsgFilterMin` / `wMsgFilterMax` **只影响"看哪一条"**：
    //    文档的语义是"只取一条**匹配**的消息"，不匹配的消息**必须留在队列里**（FIFO / 不过滤掉）。
    // ② `TranslateMessage` 把 `WM_KEYDOWN` / `WM_SYSKEYDOWN` 翻成 `WM_CHAR` / `WM_SYSCHAR`。
    // ★ 判据全部走 **guest 调 shim 的公开接口**（⛔ 不调内部函数）：调用方看得见的结果才算合同。
    // ★ 每条用例之间**只经 `WindowManager` 的公开状态**（`queueSize` / `peek`）检查。
    // =================================================================================
    g_current_case = "peek-setup";
    {
        // 前几阶段留下过 `WM_QUIT` 虚拟项（`PostQuitMessage`）⇒ 先清空，过滤用例的起点必须是空队列。
        lift::WinMessage drained;
        while (f.cpu.windows->peek(&drained, true)) {
        }
        std::vector<std::uint8_t> z6(0x40, 0);
        LIFT_CHECK(f.placeData(kRes6, z6.data(), 0x100));
        const std::uint32_t msg_slots[] = {kMsg6A, kMsg6B, kMsg6C, kMsg6D, kMsg6E, kMsg6F};
        for (const std::uint32_t slot : msg_slots) {
            LIFT_CHECK(f.placeData(slot, z6.data(), z6.size()));
        }
        LIFT_CHECK(f.placeData(kHwnd2Slot, z6.data(), 4));
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(f.cpu.windows->queueSize()), 0u);
        f.cpu.running = true;  // 第五阶段的 trap 已经停机；第六阶段只判消息队列（显式复位）
        f.cpu.stop_why = nullptr;
        f.cpu.stop_kind = lift::HostStopKind::None;
    }

    // ---- ① hwnd 过滤：队列里只有 B 的消息 ⇒ `PeekMessageA(hwnd=A)` 返回 0，且 B 的消息**仍在队列** ----
    g_current_case = "peek-filter-keeps-messages";
    {
        // 第二个窗口 B（同一个窗口类 / 同一个 WndProc；CreateWindowExA 只同步发 WM_CREATE，不进队列）
        f.mem.wr32(kHwnd2Slot,
                   call(f, "user32", "CreateWindowExA",
                        {0u, kClassName, kTitle, 0x90CB0000u, 0u, 0u, 1286u, 764u, 0u, 0u, 0u, 0u}));
        const std::uint32_t hwnd2 = f.mem.rd32(kHwnd2Slot);
        call(f, "user32", "PostMessageA", {hwnd2, 0x0402u, 0x55u, 0u});
        // PeekMessageA(&msgA, A, 0, 0, PM_REMOVE) ⇒ **0**（不匹配的那条不许被取走）
        f.mem.wr32(kRes6, call(f, "user32", "PeekMessageA", {kMsg6A, hwnd, 0u, 0u, 1u}));
        // 随后 PeekMessageA(&msgB, B, 0, 0, PM_REMOVE) ⇒ 1，内容是**同一条**
        f.mem.wr32(kRes6 + 4, call(f, "user32", "PeekMessageA", {kMsg6B, hwnd2, 0u, 0u, 1u}));

        auto res6 = [&](std::uint32_t off) { return f.mem.rd32(kRes6 + off); };
        LIFT_CHECK(hwnd2 != 0);
        LIFT_CHECK(hwnd2 != hwnd);
        // ★ 修前的实现会把 B 的那条在 `PeekMessageA(A)` 里取走 ⇒ res6(0) 仍是 0（骗过第一条断言），
        //   但 res6(4) 会变 0 ⇒ "消息还在队列"这件事由第二条断言当场证伪。
        LIFT_CHECK_EQ_U32(res6(0), 0u);
        LIFT_CHECK_EQ_U32(res6(4), 1u);
        LIFT_CHECK_EQ_U32(f.mem.rd32(kMsg6B + 0), hwnd2);
        LIFT_CHECK_EQ_U32(f.mem.rd32(kMsg6B + 4), 0x0402u);
        LIFT_CHECK_EQ_U32(f.mem.rd32(kMsg6B + 8), 0x55u);
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(f.cpu.windows->queueSize()), 0u);
    }

    // ---- ② min/max 过滤：队首在范围外、第二条在范围内 ⇒ 只取范围内那条，范围外的**仍在队首** ----
    g_current_case = "peek-filter-range";
    {
        // PostMessageA(A, 0x0401, 0x66, 0)：**队首**，不在 [0x0400, 0x0400]
        call(f, "user32", "PostMessageA", {hwnd, 0x0401u, 0x66u, 0u});
        // PostMessageA(A, 0x0400, 0x77, 0)：在范围内，排在第二条
        call(f, "user32", "PostMessageA", {hwnd, 0x0400u, 0x77u, 0u});
        // PeekMessageA(&msgA, A, 0x0400, 0x0400, PM_REMOVE) ⇒ 1 + 0x0400（**跳过**队首的那条）
        f.mem.wr32(kRes6, call(f, "user32", "PeekMessageA", {kMsg6A, hwnd, 0x0400u, 0x0400u, 1u}));
        // 无过滤 PeekMessageA(&msgB, A, 0, 0, PM_REMOVE) ⇒ 1 + 0x0401（队首那条**没被吞**、顺序不变）
        f.mem.wr32(kRes6 + 4, call(f, "user32", "PeekMessageA", {kMsg6B, hwnd, 0u, 0u, 1u}));

        auto res6 = [&](std::uint32_t off) { return f.mem.rd32(kRes6 + off); };
        LIFT_CHECK_EQ_U32(res6(0), 1u);
        LIFT_CHECK_EQ_U32(f.mem.rd32(kMsg6A + 4), 0x0400u);
        LIFT_CHECK_EQ_U32(f.mem.rd32(kMsg6A + 8), 0x77u);
        // ★ 修前的实现会先把队首那条 `peek(true)` 取走 ⇒ 这里拿到 0（队列里已经没有了）。
        LIFT_CHECK_EQ_U32(res6(4), 1u);
        LIFT_CHECK_EQ_U32(f.mem.rd32(kMsg6B + 4), 0x0401u);
        LIFT_CHECK_EQ_U32(f.mem.rd32(kMsg6B + 8), 0x66u);
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(f.cpu.windows->queueSize()), 0u);
    }

    // ---- ③ PM_NOREMOVE 只窥视：同一队列项可以被**连续两次**看到，真正取走才少一条 ----
    g_current_case = "peek-noremove-keeps";
    {
        call(f, "user32", "PostMessageA", {hwnd, 0x0403u, 0x88u, 0u});
        // 两次 PM_NOREMOVE 都要返回 1（同一项，没被第一次取走）
        f.mem.wr32(kRes6, call(f, "user32", "PeekMessageA", {kMsg6A, hwnd, 0u, 0u, 0u}));
        f.mem.wr32(kRes6 + 4, call(f, "user32", "PeekMessageA", {kMsg6B, hwnd, 0u, 0u, 0u}));

        auto res6 = [&](std::uint32_t off) { return f.mem.rd32(kRes6 + off); };
        LIFT_CHECK_EQ_U32(res6(0), 1u);
        LIFT_CHECK_EQ_U32(res6(4), 1u);
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(f.cpu.windows->queueSize()), 1u);  // ⛔ 没被 pop

        // 第二次：PM_REMOVE 才真的取走
        f.mem.wr32(kRes6 + 8, call(f, "user32", "PeekMessageA", {kMsg6A, hwnd, 0u, 0u, 1u}));
        LIFT_CHECK_EQ_U32(res6(8), 1u);
        LIFT_CHECK_EQ_U32(f.mem.rd32(kMsg6A + 4), 0x0403u);
        LIFT_CHECK_EQ_U32(f.mem.rd32(kMsg6A + 8), 0x88u);
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(f.cpu.windows->queueSize()), 0u);
    }

    // ---- ④ TranslateMessage：WM_KEYDOWN ⇒ WM_CHAR（wParam = 字符、lParam 沿用按键消息的位） ----
    //
    // 覆盖：`VK_A`（Shift / CapsLock 两种大小写来源）· `VK_RETURN` ⇒ `\r` · `WM_SYSKEYDOWN` ⇒ `WM_SYSCHAR`
    // · **未覆盖的键**（`VK_ESCAPE`）不投字符消息（`TranslateMessage` 仍按文档返回非零）。
    // ★ 真机泵的顺序：先 `PeekMessage(PM_REMOVE)` 把按键消息取出来，再 `TranslateMessage(&msg)`。
    g_current_case = "translate-keydown-char";
    {
        auto emitKeyToChar = [&](std::uint32_t key_msg, std::uint32_t vk, std::uint32_t scancode,
                                 std::uint32_t in_ea, std::uint32_t out_ea, std::uint32_t res_off,
                                 std::uint32_t char_msg) {
            call(f, "user32", "PostMessageA",
                 {hwnd, key_msg, vk, 1u | (scancode << 16)});  // lParam：repeat=1 | scancode<<16
            // PeekMessageA(&in, A, 0, 0, PM_REMOVE) ⇒ 1
            f.mem.wr32(kRes6 + res_off,
                       call(f, "user32", "PeekMessageA", {in_ea, hwnd, 0u, 0u, 1u}));
            // TranslateMessage(&in) ⇒ 文档：按键消息无论翻译与否都返回非零
            f.mem.wr32(kRes6 + res_off + 4, call(f, "user32", "TranslateMessage", {in_ea}));
            // PeekMessageA(&out, A, char_msg, char_msg, PM_REMOVE) ⇒ 1（只查字符消息）
            f.mem.wr32(kRes6 + res_off + 8,
                       call(f, "user32", "PeekMessageA", {out_ea, hwnd, char_msg, char_msg, 1u}));
        };

        // Shift / CapsLock 从**已有按键状态表**读（`WindowManager::setKeyDown` —— 与 GetAsyncKeyState 同源）
        f.cpu.windows->setKeyDown(0x10u, false);  // VK_SHIFT
        f.cpu.windows->setKeyDown(0x14u, false);  // VK_CAPITAL

        emitKeyToChar(0x0100u, 0x41u, 0x1Eu, kMsg6A, kMsg6B, 0, 0x0102u);   // VK_A ⇒ 'a'
        emitKeyToChar(0x0100u, 0x0Du, 0x1Cu, kMsg6C, kMsg6D, 12, 0x0102u);  // VK_RETURN ⇒ '\r'
        emitKeyToChar(0x0104u, 0x41u, 0x1Eu, kMsg6E, kMsg6F, 24, 0x0106u);  // WM_SYSKEYDOWN ⇒ WM_SYSCHAR
        // 未覆盖的键（VK_ESCAPE）：TranslateMessage 返回非零，但**不投** WM_CHAR
        call(f, "user32", "PostMessageA", {hwnd, 0x0100u, 0x1Bu, 1u | (0x01u << 16)});
        call(f, "user32", "PeekMessageA", {kMsg6A, hwnd, 0u, 0u, 1u});  // 取走 ESC 的 keydown
        f.mem.wr32(kRes6 + 36, call(f, "user32", "TranslateMessage", {kMsg6A}));
        // PM_REMOVE：队列里应**没有** WM_CHAR ⇒ 0
        f.mem.wr32(kRes6 + 40, call(f, "user32", "PeekMessageA", {kMsg6A, hwnd, 0u, 0u, 1u}));

        auto res6 = [&](std::uint32_t off) { return f.mem.rd32(kRes6 + off); };
        // VK_A ⇒ 'a'
        LIFT_CHECK_EQ_U32(res6(0), 1u);
        LIFT_CHECK_EQ_U32(res6(4), 1u);
        LIFT_CHECK_EQ_U32(res6(8), 1u);
        LIFT_CHECK_EQ_U32(f.mem.rd32(kMsg6B + 0), hwnd);
        LIFT_CHECK_EQ_U32(f.mem.rd32(kMsg6B + 4), 0x0102u);  // WM_CHAR
        LIFT_CHECK_EQ_U32(f.mem.rd32(kMsg6B + 8), 0x61u);    // 'a'
        // lParam：重复计数 / scancode 位沿用按键消息（0x001E0001）
        LIFT_CHECK_EQ_U32(f.mem.rd32(kMsg6B + 12), 0x001E0001u);

        // VK_RETURN ⇒ '\r'
        LIFT_CHECK_EQ_U32(res6(12), 1u);
        LIFT_CHECK_EQ_U32(res6(16), 1u);
        LIFT_CHECK_EQ_U32(res6(20), 1u);
        LIFT_CHECK_EQ_U32(f.mem.rd32(kMsg6D + 4), 0x0102u);
        LIFT_CHECK_EQ_U32(f.mem.rd32(kMsg6D + 8), 0x0Du);
        LIFT_CHECK_EQ_U32(f.mem.rd32(kMsg6D + 12), 0x001C0001u);

        // WM_SYSKEYDOWN ⇒ WM_SYSCHAR（同一张表、同一个字符）
        LIFT_CHECK_EQ_U32(res6(24), 1u);
        LIFT_CHECK_EQ_U32(res6(28), 1u);
        LIFT_CHECK_EQ_U32(res6(32), 1u);
        LIFT_CHECK_EQ_U32(f.mem.rd32(kMsg6F + 4), 0x0106u);
        LIFT_CHECK_EQ_U32(f.mem.rd32(kMsg6F + 8), 0x61u);

        // 未覆盖的键：不投 WM_CHAR（保持修前的"没有字符消息"行为），但返回值仍按文档非零
        LIFT_CHECK_EQ_U32(res6(36), 1u);
        LIFT_CHECK_EQ_U32(res6(40), 0u);
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(f.cpu.windows->queueSize()), 0u);

        // Shift 按下 ⇒ 'A'（状态从**同一份**按键表读；⛔ 不新开一份）
        f.cpu.windows->setKeyDown(0x10u, true);
        emitKeyToChar(0x0100u, 0x41u, 0x1Eu, kMsg6A, kMsg6B, 0, 0x0102u);
        LIFT_CHECK_EQ_U32(res6(8), 1u);
        LIFT_CHECK_EQ_U32(f.mem.rd32(kMsg6B + 8), 0x41u);  // 'A'
        f.cpu.windows->setKeyDown(0x10u, false);

        // CapsLock 按下 ⇒ 'A'；CapsLock + Shift ⇒ 'a'（XOR，与 Windows 的 WM_CHAR 一致）
        f.cpu.windows->setKeyDown(0x14u, true);
        emitKeyToChar(0x0100u, 0x41u, 0x1Eu, kMsg6A, kMsg6B, 0, 0x0102u);
        LIFT_CHECK_EQ_U32(res6(8), 1u);
        LIFT_CHECK_EQ_U32(f.mem.rd32(kMsg6B + 8), 0x41u);  // CapsLock ⇒ 'A'

        f.cpu.windows->setKeyDown(0x10u, true);
        emitKeyToChar(0x0100u, 0x41u, 0x1Eu, kMsg6A, kMsg6B, 0, 0x0102u);
        LIFT_CHECK_EQ_U32(res6(8), 1u);
        LIFT_CHECK_EQ_U32(f.mem.rd32(kMsg6B + 8), 0x61u);  // CapsLock + Shift ⇒ 'a'
        f.cpu.windows->setKeyDown(0x10u, false);
        f.cpu.windows->setKeyDown(0x14u, false);
    }

    // =================================================================================
    // 第七阶段（2026-12-03 追加）：7 个**动态 `GetProcAddress` 未登记名**补成显式 shim。
    //   ★ 判据（会红）：
    //     ① 两个模块 `LoadLibraryA` 后逐个名字 `GetProcAddress` 非 0、`last_error` 不再是 127；
    //     ② 真调用 7 个实现：返回值 / 出参 / 日志是**显式失败或 headless 真值**（⛔ 不假成功）；
    //     ③ 负控：未登记名仍 0+127；`dwmapi` 仍不可装载（0+126）。
    //   ⛔ 本阶段不写剪贴板、不依赖 GPU。
    // =================================================================================
    g_current_case = "dyn-imports-setup";
    {
        const std::vector<std::uint8_t> scratch(0x400, 0);
        LIFT_CHECK(f.placeData(kDynScratch, scratch.data(), scratch.size()));

        // ---- ⓪ 无窗口口径：新开一台 bare 夹具（⛔ 不破坏本夹具里已建的窗口）----
        //   GetActiveWindow / GetLastActivePopup 在**没有任何窗口**时必须是 0（与主窗口口径一致）。
        {
            lift_fixture::Bare bare;
            std::string berr;
            g_current_case = "dyn-active-window-none";
            LIFT_CHECK(bare.ok);
            lift::registerUser32WindowShims(bare.shims);
            LIFT_CHECK(bare.shims.find("user32", "GetActiveWindow") != nullptr);
            LIFT_CHECK(bare.shims.find("user32", "GetLastActivePopup") != nullptr);
            bare.invoke("user32", "GetActiveWindow", {});
            LIFT_CHECK_EQ_U32(bare.cpu.eax(), 0u);
            bare.invoke("user32", "GetLastActivePopup", {0u});
            LIFT_CHECK_EQ_U32(bare.cpu.eax(), 0u);
        }

        // ---- ① LoadLibrary + GetProcAddress：7 个名字逐个非 0、错误码不再是 127 ----
        g_current_case = "dyn-load-library";
        const std::uint32_t user32_h =
            call(f, "kernel32", "LoadLibraryA", {scratchAscii(f, "user32.dll")});
        const std::uint32_t oleaut32_h =
            call(f, "kernel32", "LoadLibraryA", {scratchAscii(f, "oleaut32.dll")});
        LIFT_CHECK_NE_U32(user32_h, 0u);
        LIFT_CHECK_NE_U32(oleaut32_h, 0u);
        if (user32_h != 0 && oleaut32_h != 0) {
            struct DynProc {
                std::uint32_t module;
                const char* name;
            };
            const DynProc procs[] = {
                {user32_h, "MessageBoxW"},
                {user32_h, "GetActiveWindow"},
                {user32_h, "GetLastActivePopup"},
                {user32_h, "GetUserObjectInformationW"},
                {user32_h, "GetProcessWindowStation"},
                {oleaut32_h, "LoadTypeLib"},
                {oleaut32_h, "LoadRegTypeLib"},
            };
            g_current_case = "dyn-getprocaddress";
            for (const DynProc& p : procs) {
                // 先清错误码 ⇒ "不再 127"这句是**这一条**的读数，不是上一条的残留。
                f.cpu.shim.last_error = 0;
                const std::uint32_t ea = call(f, "kernel32", "GetProcAddress",
                                              {p.module, scratchAscii(f, p.name)});
                LIFT_CHECK_NE_U32(ea, 0u);
                LIFT_CHECK_NE_U32(f.cpu.shim.last_error, 127u);
            }

            // 负控：未登记名必须仍走 0 + 127（⛔ 不是被"任何名字都给你一个 thunk"糊过去）
            g_current_case = "dyn-negative-unregistered";
            f.cpu.shim.last_error = 0;
            LIFT_CHECK_EQ_U32(call(f, "kernel32", "GetProcAddress",
                                   {user32_h, scratchAscii(f, "DefinitelyNotAnExport")}),
                              0u);
            LIFT_CHECK_EQ_U32(f.cpu.shim.last_error, 127u);
        }

        // 负控：dwmapi 不在可装载表 ⇒ LoadLibraryA 先失败（0 + 126），GetProcAddress 根本不执行。
        g_current_case = "dyn-negative-dwmapi";
        f.cpu.shim.last_error = 0;
        LIFT_CHECK_EQ_U32(call(f, "kernel32", "LoadLibraryA", {scratchAscii(f, "dwmapi.dll")}), 0u);
        LIFT_CHECK_EQ_U32(f.cpu.shim.last_error, 126u);
        // ★ 两名字没有登记在任何模块下（模块不可装载 ⇒ 根本走不到 GetProcAddress）；这里只钉
        //   "不会有人为了绕过 dwmapi 的不可装载而把它挂到 user32 下"。
        LIFT_CHECK(f.shims.find("dwmapi", "DwmIsCompositionEnabled") == nullptr);
        LIFT_CHECK(f.shims.find("dwmapi", "DwmEnableComposition") == nullptr);

        // ---- ② 真调用：活动窗口 / popup（有主窗口 ⇒ 主窗口 HWND）----
        g_current_case = "dyn-active-window-main";
        const std::uint32_t primary = f.cpu.windows->primaryWindow();
        LIFT_CHECK_NE_U32(primary, 0u);
        LIFT_CHECK(f.shims.find("user32", "GetActiveWindow") != nullptr);
        LIFT_CHECK(f.shims.find("user32", "GetLastActivePopup") != nullptr);
        LIFT_CHECK_EQ_U32(call(f, "user32", "GetActiveWindow", {}), primary);
        LIFT_CHECK_EQ_U32(call(f, "user32", "GetLastActivePopup", {primary}), primary);

        // ---- ② 真调用：window station / user object（headless ⇒ 0 + ERROR_INVALID_HANDLE(6)）----
        g_current_case = "dyn-window-station";
        for (std::uint32_t i = 0; i < 4; ++i) f.mem.wr32(kDynUoiBuf + i * 4u, 0xAAAAAAAAu);
        f.mem.wr32(kDynUoiLen, 0xBBBBBBBBu);
        std::uint32_t station = 0;
        std::uint32_t uoi_zero = 0;
        std::uint32_t uoi_fake = 0;
        std::string log_station;
        f.cpu.shim.last_error = 0;
        {
            StderrCapture cc;
            LIFT_CHECK(cc.begin());
            station = call(f, "user32", "GetProcessWindowStation", {});
            // ★ 立刻断言：否则后面的 UOI 也会写 6，station 坏掉时仍会绿。
            LIFT_CHECK_EQ_U32(f.cpu.shim.last_error, 6u);
            uoi_zero = call(f, "user32", "GetUserObjectInformationW",
                            {0u, 2u, kDynUoiBuf, 16u, kDynUoiLen});
            uoi_fake = call(f, "user32", "GetUserObjectInformationW",
                            {0x00020004u, 2u, kDynUoiBuf, 16u, kDynUoiLen});
            log_station = cc.end();
        }
        LIFT_CHECK_EQ_U32(station, 0u);
        LIFT_CHECK_EQ_U32(uoi_zero, 0u);
        LIFT_CHECK_EQ_U32(uoi_fake, 0u);
        LIFT_CHECK_EQ_U32(f.cpu.shim.last_error, 6u);
        // ⛔ 不写假数据：出参缓冲 / lpnLengthNeeded 必须保持哨兵（没有被"编造的名字/长度"覆盖）
        LIFT_CHECK_EQ_U32(f.mem.rd32(kDynUoiBuf), 0xAAAAAAAAu);
        LIFT_CHECK_EQ_U32(f.mem.rd32(kDynUoiLen), 0xBBBBBBBBu);
        LIFT_CHECK(log_station.find("GetProcessWindowStation") != std::string::npos);
        LIFT_CHECK(log_station.find("headless") != std::string::npos);
        LIFT_CHECK(log_station.find("ERROR_INVALID_HANDLE") != std::string::npos);

        // ---- ② 真调用：oleaut32 的两个类型库加载必须**明确失败**（⛔ 不返回假成功）----
        g_current_case = "dyn-oleaut32-fail";
        f.mem.wr32(kDynOutA, 0xDEADBEEFu);
        f.mem.wr32(kDynOutB, 0xDEADBEEFu);
        for (std::uint32_t i = 0; i < 4; ++i) f.mem.wr32(kDynGuid + i * 4u, 0u);
        scratchWide(f, kDynLibName, u"C:\\fixture\\missing.tlb");
        std::uint32_t ltl = 0;
        std::uint32_t lrl = 0;
        std::string log_ole;
        {
            StderrCapture cc;
            LIFT_CHECK(cc.begin());
            ltl = call(f, "oleaut32", "LoadTypeLib", {kDynLibName, kDynOutA});
            lrl = call(f, "oleaut32", "LoadRegTypeLib",
                       {kDynGuid, 0x0001u, 0x0000u, 0x0409u, kDynOutB});
            log_ole = cc.end();
        }
        LIFT_CHECK_EQ_U32(ltl, 0x8002801Du);  // TYPE_E_LIBNOTREGISTERED
        LIFT_CHECK_EQ_U32(lrl, 0x8002801Du);
        LIFT_CHECK_EQ_U32(f.mem.rd32(kDynOutA), 0u);  // 空输出（⛔ 不返回假 ITypeLib）
        LIFT_CHECK_EQ_U32(f.mem.rd32(kDynOutB), 0u);
        LIFT_CHECK(log_ole.find("LoadTypeLib") != std::string::npos);
        LIFT_CHECK(log_ole.find("LoadRegTypeLib") != std::string::npos);
        LIFT_CHECK(log_ole.find("TYPE_E_LIBNOTREGISTERED") != std::string::npos);

        // ---- ② 真调用：MessageBoxW（UTF-16 文本；headless ⇒ 默认键值 + 日志）----
        g_current_case = "dyn-messageboxw";
        scratchWide(f, kDynText, u"DirectSoundが使用できません\r\n音を出力出来ません");
        scratchWide(f, kDynCaption, u"エラー：DirectSound");
        std::uint32_t mb = 0;
        std::string log_mb;
        {
            StderrCapture cc;
            LIFT_CHECK(cc.begin());
            mb = call(f, "user32", "MessageBoxW",
                      {0u, kDynText, kDynCaption, 0x41u});  // MB_OK | MB_ICONINFORMATION
            log_mb = cc.end();
        }
        LIFT_CHECK_EQ_U32(mb, 1u);  // headless：MB_OK 的默认键 = IDOK(1)
        LIFT_CHECK(log_mb.find("MessageBoxW") != std::string::npos);
        LIFT_CHECK(log_mb.find("caption=\"エラー：DirectSound\"") != std::string::npos);
        LIFT_CHECK(log_mb.find("text=\"DirectSoundが使用できません\\r\\n音を出力出来ません\"") !=
                   std::string::npos);
        LIFT_CHECK(log_mb.find("headless / 没有窗口 sink") != std::string::npos);
    }

    // =================================================================================
    // 第八阶段：全屏（borderless）的**建窗同步点**（`CreateWindowExA` 按 style 判一次）
    //
    // 判据（红了意味着什么）：
    //   ① 主窗口 + style=0x90000000（**无** `WS_CAPTION`）⇒ sink 收到 `setGuestWindowMode(true)`；
    //   ② 主窗口 + style=0x90CB0000（有 `WS_CAPTION`）⇒ sink 收到 `false`（极性与 ① 相反）；
    //   ③ `WS_CHILD` 的主窗口 / **非主窗口**（第二窗口，含未注册的类）⇒ **不调用**。
    //   ★ 改前红：`PresentSink` 没有这个接口（编译失败）或 `shimCreateWindowExA` 不通知（计数 0）。
    //   ★ 实现判据（任务单第 3 条）= `hwnd == primaryWindow()` 且非 `WS_CHILD`，**不含**类名比较
    //     ⇒ "不存在的类"这一条只能以**非主窗口**构造（它守的是"只碰主窗口"，不是"按类名过滤"）。
    //     本阶段的窗口最后全部回收，不影响前面阶段的断言。
    // =================================================================================
    g_current_case = "create-window-mode";
    {
        // `primaryWindow()` = 第一个**未销毁**窗口 ⇒ 本阶段新建的那个必须成为主窗口。
        // 先回收前几阶段留下的窗口（⛔ 不走 DestroyWindow shim：那会派发 WM_DESTROY，
        // 与本阶段判据无关；`destroyWindow` 是同一份宿主状态的最小动作）。
        for (int guard = 0; guard < 8 && f.cpu.windows->primaryWindow() != 0; ++guard) {
            LIFT_CHECK(f.cpu.windows->destroyWindow(f.cpu.windows->primaryWindow()));
        }
        LIFT_CHECK_EQ_U32(f.cpu.windows->primaryWindow(), 0u);

        auto* sink_raw = new CreateModeSink();
        f.presenter().setSink(std::unique_ptr<lift::PresentSink>(sink_raw));
        CreateModeSink* sink = sink_raw;
        LIFT_CHECK(f.presenter().hasSink());

        auto create = [&](std::uint32_t cls_ea, std::uint32_t style) {
            return call(f, "user32", "CreateWindowExA",
                        {0u, cls_ea, kTitle, style, 0u, 0u, 1286u, 764u, 0u, 0u, 0u, 0u});
        };
        auto drop = [&](std::uint32_t h) { LIFT_CHECK(f.cpu.windows->destroyWindow(h)); };

        // ① 主窗口 + 0x90000000（无 WS_CAPTION）⇒ 全屏
        const std::uint32_t w1 = create(kClassName, 0x90000000u);
        LIFT_CHECK_NE_U32(w1, 0u);
        LIFT_CHECK_EQ_U32(f.cpu.windows->primaryWindow(), w1);
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(sink->calls.size()), 1u);
        if (sink->calls.size() == 1) LIFT_CHECK(sink->calls[0]);

        // ② 第二窗口（**未注册的类**，同一 style）⇒ 不是主窗口 ⇒ 不调用
        std::memcpy(f.mem.host(kDynScratch), "NotRegistered", sizeof("NotRegistered"));
        const std::uint32_t w2 = create(kDynScratch, 0x90000000u);
        LIFT_CHECK_NE_U32(w2, 0u);
        LIFT_CHECK_NE_U32(w2, w1);
        LIFT_CHECK_EQ_U32(f.cpu.windows->primaryWindow(), w1);  // 前提：主窗口仍是 w1
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(sink->calls.size()), 1u);

        // ③ `WS_CHILD` 的主窗口（回收之后它是唯一窗口）⇒ 不调用（子窗口不是"占满屏形态"）
        drop(w2);
        drop(w1);
        const std::uint32_t w3 = create(kClassName, 0x90000000u | 0x40000000u /*WS_CHILD*/);
        LIFT_CHECK_NE_U32(w3, 0u);
        LIFT_CHECK_EQ_U32(f.cpu.windows->primaryWindow(), w3);
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(sink->calls.size()), 1u);

        // ④ 主窗口 + 0x90CB0000（有 WS_CAPTION）⇒ 窗口态；极性写反了这一条必红
        drop(w3);
        const std::uint32_t w4 = create(kClassName, 0x90CB0000u);
        LIFT_CHECK_NE_U32(w4, 0u);
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(sink->calls.size()), 2u);
        if (sink->calls.size() == 2) LIFT_CHECK(!sink->calls[1]);
        drop(w4);
    }

    return finish("user32-window");
}
