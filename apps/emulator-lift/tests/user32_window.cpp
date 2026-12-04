// emulator-lift · user32 窗口 / 消息泵端到端（P0 / B1+B6；pure）
//
// 判据：guest 调 RegisterClassExA → CreateWindowExA → SendMessageA / PostMessageA / PeekMessageA /
//       DispatchMessageA，WndProc 真的被调、消息真的被记录、返回值/栈平衡正确。
// ★ 这是 P0 的"完整消息泵"夹具；不需要游戏 / 资产。
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

#include "check.h"
#include "runtime/cp932.h"
#include "interp/machine.h"
#include "runtime/region.h"
#include "win32-shim/register.h"

namespace {

constexpr std::uint32_t kCode = 0x00401000u;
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
constexpr std::uint32_t kStubBase = 0x7FF80000u;
constexpr std::uint32_t kSentinel = 0xFFFFFFFFu;

// 第二阶段（M2 输入 / 光标 / 监控器 / 系统参数 / 菜单族）用的落点
constexpr std::uint32_t kCode2 = 0x00401300u;
constexpr std::uint32_t kPoint = 0x00403100u;        // POINT (8)
constexpr std::uint32_t kMonitorInfo = 0x00403140u;  // MONITORINFO (40)
constexpr std::uint32_t kSpiOut = 0x00403180u;       // BOOL (4)
constexpr std::uint32_t kRes2 = 0x00403200u;         // 结果槽（0x80 = 32 个 dword）
constexpr std::uint32_t kCursorFile = 0x00402180u;   // "mouse.cur"

// 第三阶段（M2 · P4：GDI region + 窗口无效区）用的落点。
// ★ 刻意放在 0x405000+：与上面两段代码 / 数据（0x401000–0x403300）隔开，⛔ 不与它们重叠。
constexpr std::uint32_t kCode3 = 0x00405000u;       // 第三段 guest 代码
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

// 第四阶段（2026-11-05 追加）：MessageBoxA 的 caption / text 必须按 **CP932 → UTF-8** 进日志。
// ★ 落点同样隔开（0x407000+），⛔ 不与前三段重叠。
constexpr std::uint32_t kCode4 = 0x00407000u;        // 第四段 guest 代码（只有一条 MessageBoxA 调用）
constexpr std::uint32_t kMBCaption = 0x00407100u;    // CP932 字节的 caption（NUL 结尾）
constexpr std::uint32_t kMBText = 0x00407200u;       // CP932 字节的 text（NUL 结尾）
constexpr std::uint32_t kMBResult = 0x00407300u;     // 返回值槽

// 第五阶段（2026-11-13 追加）：`imm32!ImmAssociateContext` 的 **hIMC != 0** 是条件 trap。
// ★ 落点同样隔开（0x408000+），⛔ 不与前四段重叠。
constexpr std::uint32_t kCode5 = 0x00408000u;        // 第五段 guest 代码（只有一条 ImmAssociateContext）

// 第七阶段（2026-12-03 追加）：7 个动态 `GetProcAddress` 未登记名。
//   落点隔开（0x40A000+）：一块 1 KiB scratch，反复覆盖名字 / UTF-16 文本 / 出参 ⇒ 不再分配。
constexpr std::uint32_t kDynScratch = 0x0040A000u;
constexpr std::uint32_t kDynText = kDynScratch + 0x100u;      // MessageBoxW 的 UTF-16 正文
constexpr std::uint32_t kDynCaption = kDynScratch + 0x200u;   // MessageBoxW 的 UTF-16 标题
constexpr std::uint32_t kDynOutA = kDynScratch + 0x300u;      // LoadTypeLib 的 ITypeLib**
constexpr std::uint32_t kDynOutB = kDynScratch + 0x310u;      // LoadRegTypeLib 的 ITypeLib**
constexpr std::uint32_t kDynGuid = kDynScratch + 0x320u;      // LoadRegTypeLib 的 GUID
constexpr std::uint32_t kDynUoiBuf = kDynScratch + 0x340u;    // GetUserObjectInformationW 的出参缓冲
constexpr std::uint32_t kDynUoiLen = kDynScratch + 0x360u;    // GetUserObjectInformationW 的 lpnLengthNeeded
constexpr std::uint32_t kDynLibName = kDynScratch + 0x3C0u;   // LoadTypeLib 的 UTF-16 路径

struct Asm {
    // ★ `base` = 这段机器码的装载地址（第一段是 kCode；第二阶段是 kCode2）。    //   `callRel` 的位移必须相对**本段**的地址算 —— 早先写死 kCode 时，第二段的 call 全偏了 0x300。
    explicit Asm(std::uint32_t base = kCode) : base_(base) {}
    std::uint32_t base_;
    std::vector<std::uint8_t> b;
    std::uint32_t ea() const { return base_ + static_cast<std::uint32_t>(b.size()); }
    void u8(std::uint8_t v) { b.push_back(v); }
    void u32(std::uint32_t v) {
        for (int i = 0; i < 4; ++i) b.push_back(static_cast<std::uint8_t>((v >> (8 * i)) & 0xFF));
    }
    void pushImm(std::uint32_t v) { u8(0x68); u32(v); }
    void pushMem(std::uint32_t ea) { u8(0xFF); u8(0x35); u32(ea); }
    void callRel(std::uint32_t target) {
        const std::uint32_t at = ea();
        u8(0xE8);
        u32(static_cast<std::uint32_t>(static_cast<std::int32_t>(target - (at + 5))));
    }
    void storeEax(std::uint32_t ea) { u8(0xA3); u32(ea); }
    void ret() { u8(0xC3); }
};

std::uint32_t stubOf(lift::Machine& m, const char* name) {
    const lift::ShimDef* d = m.shims().find("user32", name);
    if (!d || !d->stub_ea) {
        std::fprintf(stderr, "stub missing: %s\n", name);
        return 0;
    }
    return d->stub_ea;
}

// 别的模块的桩地址（P4 的 imm32 也在这个夹具里验：它改的是窗口的输入上下文状态）
std::uint32_t stubOfIn(lift::Machine& m, const char* module, const char* name) {
    const lift::ShimDef* d = m.shims().find(module, name);
    if (!d || !d->stub_ea) {
        std::fprintf(stderr, "stub missing: %s!%s\n", module, name);
        return 0;
    }
    return d->stub_ea;
}

// 直接调一条**已注册**的 shim，不铺 guest 机器码：把 `[esp]` 放哨兵返回地址、`[esp+4…]` 放参数。
// ★ 与 `tests/loader.cpp` 的 `callShim` 同一条路径（`ShimRegistry::invoke` ⇒ 约定 / 弹参 / 返回
//   值都走真实现，不是测试手搓）；动态导入阶段只需要"名字 → 实现"的调用，不需要 guest 解码。
std::uint32_t callShimDirect(lift::Machine& m, const char* module, const char* name,
                             const std::vector<std::uint32_t>& args) {
    lift::ShimDef* def = m.shims().findMutable(module, name);
    if (def == nullptr || def->fn == nullptr) return 0;
    const std::uint32_t sp = m.layout().stack_top - 0x80u;
    std::uint32_t cursor = sp;
    m.mem().wr32(cursor, 0xFFFFFFFFu);
    cursor += 4u;
    for (const std::uint32_t a : args) {
        m.mem().wr32(cursor, a);
        cursor += 4u;
    }
    m.cpu().esp() = sp;
    m.shims().invoke(m.cpu(), *def);
    return m.cpu().eax();
}

// 把 C 串 / UTF-16 串写进同一块 scratch（反复覆盖 ⇒ 不需要分配器）
std::uint32_t scratchAscii(lift::Machine& m, const char* s) {
    std::memcpy(m.mem().host(kDynScratch), s, std::strlen(s) + 1u);
    return kDynScratch;
}
void scratchWide(lift::Machine& m, std::uint32_t ea, const std::u16string& s) {
    std::memcpy(m.mem().host(ea), s.c_str(), (s.size() + 1u) * 2u);
}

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
    lift::Machine m;
    std::string err;
    g_current_case = "setup";
    LIFT_CHECK(m.initBare(&err));
    LIFT_CHECK(m.prepareStack(&err));
    lift::registerUser32WindowShims(m.shims());
    // ★ M2 输入 / 光标 / 监控器 / 系统参数族 + 菜单族也在本夹具里（各自的断言见第二阶段）。
    lift::registerUser32InputShims(m.shims());
    lift::registerUser32MenuShims(m.shims());
    // ★ P4：imm32!ImmAssociateContext（SCOPE §1「IME 不做」）走 shell32.cpp 的注册入口。
    //   ★ 2026-11-13 用户裁决：**条件 trap** —— `hIMC==0` 仍返回 NULL（启动路径每次都这样调），
    //     `hIMC!=0` 响亮停 ⇒ 两臂分别在 `families-run`（hIMC=0）与 `imm-associate-context-himc-traps` 里验。
    lift::registerShell32Shims(m.shims());
    // ★ P4：GDI region 七条（CreateRectRgn / CreateEllipticRgnIndirect / CreatePolygonRgn / CombineRgn /
    //   GetRegionData / GetRgnBox / PtInRegion）。它们与 GetUpdateRgn / ValidateRgn 共用 `GdiRegion` 类型。
    lift::registerGdiRegionShims(m.shims());
    // ★ DeleteObject 在 gdi32_object.cpp（P2）：本夹具要验"DeleteObject 能删 region"，所以把它也装上。
    lift::registerGdiObjectShims(m.shims());
    // ★ 动态导入阶段（第七阶段）：`LoadLibraryA` / `GetProcAddress` 在 kernel32_process.cpp，
    //   `oleaut32!LoadTypeLib` / `LoadRegTypeLib` 在 quartz_video.cpp 的 oleaut32 段。
    //   只装这两族：本阶段不碰 ddraw / dsound 的动态导出。
    lift::registerProcessShims(m.shims());
    lift::registerQuartzVideoShims(m.shims());

    // 给所有 user32 窗口 shim 分配 deterministic 桩地址（bare 机器没有 bind）。
    for (std::uint32_t id = 0; id < m.shims().all().size(); ++id) {
        lift::ShimDef* d = const_cast<lift::ShimDef*>(m.shims().byId(id));
        if (!d || !d->fn) continue;
        d->stub_ea = kStubBase + id * 4u;
        m.cache().installShim(d->stub_ea, d->id);
    }

    // WNDCLASSEXA：style=0, proc=kProc, lpszClassName=kClassName
    std::vector<std::uint8_t> cls(0x30, 0);
    auto put32 = [&](std::size_t off, std::uint32_t v) {
        for (int i = 0; i < 4; ++i) cls[off + i] = static_cast<std::uint8_t>((v >> (8 * i)) & 0xFF);
    };
    put32(8, kProc);
    put32(40, kClassName);
    LIFT_CHECK(m.placeData(kClass, cls.data(), cls.size(), &err));
    const char cls_name[] = "ARCGameEngine";
    const char title[] = "test";
    LIFT_CHECK(m.placeData(kClassName, cls_name, sizeof(cls_name), &err));
    LIFT_CHECK(m.placeData(kTitle, title, sizeof(title), &err));
    const std::uint8_t zeros[0x30] = {};
    LIFT_CHECK(m.placeData(kResult, zeros, sizeof(zeros), &err));
    LIFT_CHECK(m.placeData(kMsgSlot, zeros, 4, &err));
    LIFT_CHECK(m.placeData(kCreateSeen, zeros, 4, &err));
    LIFT_CHECK(m.placeData(kShowSeen, zeros, 4, &err));
    LIFT_CHECK(m.placeData(kShowResult, zeros, 4, &err));
    LIFT_CHECK(m.placeData(kHwndSlot, zeros, 4, &err));
    LIFT_CHECK(m.placeData(kMsg, zeros, 28, &err));

    // WndProc: mov eax,[esp+8]; mov [kMsgSlot],eax; mov eax,0x1234; ret 16
    // mov eax,[esp+8]; mov [kMsgSlot],eax; cmp eax,1; jne +9;
    // mov dword [kCreateSeen],1; mov eax,0x1234; ret 16
    const std::vector<std::uint8_t> proc = {
        0x8B, 0x44, 0x24, 0x08, 0xA3, 0x00, 0x30, 0x40, 0x00, 0x83, 0xF8, 0x01, 0x75, 0x0A,
        0xC7, 0x05, 0x04, 0x30, 0x40, 0x00, 0x01, 0x00, 0x00, 0x00, 0xB8, 0x34, 0x12, 0x00,
        0x00, 0xC2, 0x10, 0x00};
    LIFT_CHECK(m.placeCode(kProc, proc.data(), proc.size(), &err));

    Asm a;
    // RegisterClassExA(&class)
    a.pushImm(kClass);
    a.callRel(stubOf(m, "RegisterClassExA"));
    a.storeEax(kResult);
    // CreateWindowExA: push param, hInstance, hMenu, parent, h, w, y, x, style, name, class, exstyle
    a.pushImm(0);            // lpParam
    a.pushImm(0);            // hInstance
    a.pushImm(0);            // hMenu
    a.pushImm(0);            // parent
    a.pushImm(764);          // height
    a.pushImm(1286);         // width
    a.pushImm(0);            // y
    a.pushImm(0);            // x
    a.pushImm(0x90CB0000u);  // style
    a.pushImm(kTitle);       // window name
    a.pushImm(kClassName);   // class
    a.pushImm(0);            // exstyle
    a.callRel(stubOf(m, "CreateWindowExA"));
    a.storeEax(kHwndSlot);
    // ShowWindowA(hwnd, SW_SHOWNORMAL) -> WM_SIZE
    a.pushImm(1);
    a.pushMem(kHwndSlot);
    a.callRel(stubOf(m, "ShowWindow"));
    a.storeEax(kShowResult);
    // 记录 ShowWindow 之后的最近消息（应为 WM_SIZE=5）
    a.u8(0xA1); a.u32(kMsgSlot);  // mov eax,[kMsgSlot]
    a.storeEax(kShowSeen);
    // SendMessageA(hwnd, 0x0400, 7, 0)
    a.pushImm(0);
    a.pushImm(7);
    a.pushImm(0x0400);
    a.pushMem(kHwndSlot);
    a.callRel(stubOf(m, "SendMessageA"));
    a.storeEax(kResult);
    // PostMessageA(hwnd, 0x0401, 9, 0)
    a.pushImm(0);
    a.pushImm(9);
    a.pushImm(0x0401);
    a.pushMem(kHwndSlot);
    a.callRel(stubOf(m, "PostMessageA"));
    // PeekMessageA(&msg, 0, 0, 0, PM_REMOVE)
    a.pushImm(1);
    a.pushImm(0);
    a.pushImm(0);
    a.pushImm(0);
    a.pushImm(kMsg);
    a.callRel(stubOf(m, "PeekMessageA"));
    a.storeEax(kPeekResult);
    // DispatchMessageA(&msg)
    a.pushImm(kMsg);
    a.callRel(stubOf(m, "DispatchMessageA"));
    a.ret();
    LIFT_CHECK(m.placeCode(kCode, a.b.data(), a.b.size(), &err));
    m.cpu().eip = kCode;

    lift::RunOptions o;
    o.until_ea = kSentinel;
    o.max_insns = 10000;
    const lift::RunResult r = m.run(o);
    g_current_case = "run";
    LIFT_CHECK_EQ_U32(r.ea, kSentinel);

    g_current_case = "window";
    const std::uint32_t hwnd = m.mem().rd32(kHwndSlot);
    LIFT_CHECK(hwnd != 0);
    lift::HostWindow* w = m.cpu().windows->find(hwnd);
    LIFT_CHECK(w != nullptr);
    if (w) {
        LIFT_CHECK_EQ_I64(w->client_w, 1280);
        LIFT_CHECK_EQ_I64(w->client_h, 720);
    }

    g_current_case = "create-message";
    LIFT_CHECK_EQ_U32(m.mem().rd32(kCreateSeen), 1u);  // WM_CREATE 真的走了一次 WndProc

    g_current_case = "show-size";
    LIFT_CHECK_EQ_U32(m.mem().rd32(kShowSeen), 5u);  // WM_SIZE
    LIFT_CHECK_EQ_U32(m.mem().rd32(kShowResult), 1u);  // WS_VISIBLE 已在 style 里

    g_current_case = "send-message";
    LIFT_CHECK_EQ_U32(m.mem().rd32(kResult), 0x1234u);

    g_current_case = "post-peek-dispatch";
    LIFT_CHECK_EQ_U32(m.mem().rd32(kMsg + 4), 0x0401u);
    LIFT_CHECK_EQ_U32(m.mem().rd32(kMsg + 8), 9u);
    LIFT_CHECK_EQ_U32(m.mem().rd32(kPeekResult), 1u);
    LIFT_CHECK_EQ_U32(m.mem().rd32(kMsgSlot), 0x0401u);

    // =================================================================================
    // 第二阶段：M2 输入 / 光标 / 监控器 / 系统参数 / 菜单族（headless 语义）
    // ★ 每条实现至少一个断言；判据 = "状态真的记了 / 返回值是 Win32 的真值"。
    //   结果槽偏移见下面的 R_* 常量（读 `m.mem()` 而不是复述代码逻辑）。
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
    LIFT_CHECK(m.placeData(kPoint, zero_buf.data(), 8, &err));
    LIFT_CHECK(m.placeData(kMonitorInfo, mi.data(), mi.size(), &err));
    LIFT_CHECK(m.placeData(kSpiOut, zero_buf.data(), 4, &err));
    LIFT_CHECK(m.placeData(kRes2, zero_buf.data(), zero_buf.size(), &err));
    LIFT_CHECK(m.placeData(kCursorFile, cursor_file, sizeof(cursor_file), &err));

    Asm b(kCode2);
    // ---- 光标：SetCursor 返回旧光标（第一次是 0，第二次是刚才设的伪句柄）----
    b.pushImm(0x00020002u);
    b.callRel(stubOf(m, "SetCursor"));
    b.storeEax(kRes2 + R_SETCUR_OLD1);
    b.pushImm(0);
    b.callRel(stubOf(m, "SetCursor"));
    b.storeEax(kRes2 + R_SETCUR_OLD2);
    // ---- SetCursorPos / GetCursorPos：虚拟位置真的被改（(320,240)）----
    b.pushImm(240);
    b.pushImm(320);
    b.callRel(stubOf(m, "SetCursorPos"));
    b.storeEax(kRes2 + R_SETCURPOS);
    b.pushImm(kPoint);
    b.callRel(stubOf(m, "GetCursorPos"));
    b.storeEax(kRes2 + R_GETCURPOS);
    // ---- ShowCursor：显示计数 1 → 2 → 1（返回值是**新**计数，不是布尔）----
    b.pushImm(1);
    b.callRel(stubOf(m, "ShowCursor"));
    b.storeEax(kRes2 + R_SHOW1);
    b.pushImm(1);
    b.callRel(stubOf(m, "ShowCursor"));
    b.storeEax(kRes2 + R_SHOW2);
    b.pushImm(0);
    b.callRel(stubOf(m, "ShowCursor"));
    b.storeEax(kRes2 + R_SHOW3);
    // ---- LoadCursorFromFileA：确定性伪句柄；⛔ 不读 .cur ----
    b.pushImm(kCursorFile);
    b.callRel(stubOf(m, "LoadCursorFromFileA"));
    b.storeEax(kRes2 + R_LOADCUR);
    // ---- 监控器：有效窗口 ⇒ 单显示器句柄；DEFAULTTONULL + 无效窗口 ⇒ NULL ----
    b.pushImm(2);  // MONITOR_DEFAULTTONEAREST
    b.pushMem(kHwndSlot);
    b.callRel(stubOf(m, "MonitorFromWindow"));
    b.storeEax(kRes2 + R_MON1);
    b.pushImm(0);  // MONITOR_DEFAULTTONULL
    b.pushImm(0x0000DEADu);
    b.callRel(stubOf(m, "MonitorFromWindow"));
    b.storeEax(kRes2 + R_MON2);
    b.pushImm(kMonitorInfo);
    b.pushMem(kRes2 + R_MON1);
    b.callRel(stubOf(m, "GetMonitorInfoA"));
    b.storeEax(kRes2 + R_MONINFO);
    // ---- SystemParametersInfoA：三条引擎 action + 一条未建模 ----
    b.pushImm(0);
    b.pushImm(kSpiOut);
    b.pushImm(0);
    b.pushImm(0x1014u);  // SPI_GETSELECTIONFADE
    b.callRel(stubOf(m, "SystemParametersInfoA"));
    b.storeEax(kRes2 + R_SPI_GETFADE);
    b.pushImm(0);
    b.pushImm(0);
    b.pushImm(0);
    b.pushImm(0x1015u);  // SPI_SETSELECTIONFADE
    b.callRel(stubOf(m, "SystemParametersInfoA"));
    b.storeEax(kRes2 + R_SPI_SETFADE);
    b.pushImm(0);
    b.pushImm(0);
    b.pushImm(0);
    b.pushImm(0x005Cu);  // SPI_GETWINDOWSEXTENSION（NT 家族 ⇒ FALSE）
    b.callRel(stubOf(m, "SystemParametersInfoA"));
    b.storeEax(kRes2 + R_SPI_EXT);
    b.pushImm(0);
    b.pushImm(0);
    b.pushImm(0);
    b.pushImm(0x1234u);  // 未建模 action ⇒ FALSE
    b.callRel(stubOf(m, "SystemParametersInfoA"));
    b.storeEax(kRes2 + R_SPI_UNKNOWN);
    // ---- MsgWaitForMultipleObjects：空队列 + 0ms ⇒ WAIT_TIMEOUT；有消息 ⇒ 0+nCount ----
    b.pushImm(0x0048u);
    b.pushImm(0);
    b.pushImm(0);
    b.pushImm(0);
    b.pushImm(0);
    b.callRel(stubOf(m, "MsgWaitForMultipleObjects"));
    b.storeEax(kRes2 + R_MSGW_EMPTY);
    b.pushImm(0);
    b.pushImm(0);
    b.pushImm(0x0401u);
    b.pushMem(kHwndSlot);
    b.callRel(stubOf(m, "PostMessageA"));
    b.pushImm(0x0048u);
    b.pushImm(0);
    b.pushImm(0);
    b.pushImm(0);
    b.pushImm(0);
    b.callRel(stubOf(m, "MsgWaitForMultipleObjects"));
    b.storeEax(kRes2 + R_MSGW_MSG);
    b.pushImm(1);  // 把刚才那条消息取走（PM_REMOVE）
    b.pushImm(0);
    b.pushImm(0);
    b.pushImm(0);
    b.pushImm(kMsg);
    b.callRel(stubOf(m, "PeekMessageA"));
    b.pushImm(0x0048u);
    b.pushImm(0);
    b.pushImm(0);
    b.pushImm(5);  // 有限超时 ⇒ 推进虚拟时钟后 WAIT_TIMEOUT
    b.pushImm(0);
    b.callRel(stubOf(m, "MsgWaitForMultipleObjects"));
    b.storeEax(kRes2 + R_MSGW_TIMEOUT);
    // ---- WM_QUIT 也是队列里的一条消息（peekAt 的队尾虚拟项）⇒ 0ms 等待应立刻返回 0 ----
    b.pushImm(0);
    b.callRel(stubOf(m, "PostQuitMessage"));
    b.pushImm(0x0048u);
    b.pushImm(0);
    b.pushImm(0);
    b.pushImm(0);
    b.pushImm(0);
    b.callRel(stubOf(m, "MsgWaitForMultipleObjects"));
    b.storeEax(kRes2 + R_MSGW_QUIT);
    // ---- UnhookWindowsHookEx：本线没有装过钩子 ⇒ TRUE + 日志 ----
    b.pushImm(0x00001234u);
    b.callRel(stubOf(m, "UnhookWindowsHookEx"));
    b.storeEax(kRes2 + R_UNHOOK);
    // ---- 菜单族（SCOPE §1 永久 no-op）：GetMenu 反映窗口状态，其余是假句柄 / TRUE ----
    b.pushMem(kHwndSlot);
    b.callRel(stubOf(m, "GetMenu"));
    b.storeEax(kRes2 + R_GETMENU0);
    b.pushImm(0);
    b.pushImm(0);
    b.callRel(stubOf(m, "LoadMenuA"));
    b.storeEax(kRes2 + R_LOADMENU);
    b.pushMem(kRes2 + R_LOADMENU);
    b.pushMem(kHwndSlot);
    b.callRel(stubOf(m, "SetMenu"));
    b.storeEax(kRes2 + R_SETMENU);
    b.pushMem(kHwndSlot);
    b.callRel(stubOf(m, "GetMenu"));
    b.storeEax(kRes2 + R_GETMENU1);
    b.pushImm(2);
    b.pushImm(0x00010001u);
    b.callRel(stubOf(m, "GetSubMenu"));
    b.storeEax(kRes2 + R_GETSUBMENU);
    b.pushImm(0);
    b.pushMem(kHwndSlot);
    b.callRel(stubOf(m, "GetSystemMenu"));
    b.storeEax(kRes2 + R_GETSYSMENU);
    b.pushImm(0);
    b.pushImm(0xF030u);
    b.pushImm(0x00010003u);
    b.callRel(stubOf(m, "RemoveMenu"));
    b.storeEax(kRes2 + R_REMOVEMENU);
    b.pushMem(kHwndSlot);
    b.callRel(stubOf(m, "DrawMenuBar"));
    b.storeEax(kRes2 + R_DRAWMENUBAR);
    b.pushImm(0x00010001u);
    b.callRel(stubOf(m, "DestroyMenu"));
    b.storeEax(kRes2 + R_DESTROYMENU);
    // ---- GetSystemMetrics（引擎用到的 index：0/1/7/8/23）----
    b.pushImm(23);  // SM_SWAPBUTTON ⇒ 0
    b.callRel(stubOf(m, "GetSystemMetrics"));
    b.storeEax(kRes2 + R_SM23);
    b.pushImm(0);  // SM_CXSCREEN
    b.callRel(stubOf(m, "GetSystemMetrics"));
    b.storeEax(kRes2 + R_SM0);
    // ---- imm32!ImmAssociateContext（hIMC == 0 = 摘除 IME）：真机没有 IME 时也返回 NULL ----
    //   ★ 2026-11-13 用户裁决：**只有 hIMC != 0** 才 trap；启动路径 `0x4BB0C4` 传的就是 NULL，
    //     所以这一臂必须**照跑**（它要是 trap，每次有窗口的 boot 都会停）。
    b.pushImm(0);            // hIMC = NULL（摘除输入上下文）
    b.pushMem(kHwndSlot);    // hwnd
    b.callRel(stubOfIn(m, "imm32", "ImmAssociateContext"));
    b.storeEax(kRes2 + R_IMM);
    b.ret();
    LIFT_CHECK(m.placeCode(kCode2, b.b.data(), b.b.size(), &err));
    // ★ 第二阶段是**另一段 guest 代码**：重新摆一次栈（`esp = stack_top-4`、写哨兵）——
    //   第一阶段的 `ret` 已经把哨兵弹掉了，不重置的话第二段的 `ret` 会弹到垃圾地址。
    LIFT_CHECK(m.prepareStack(&err));
    m.cpu().eip = kCode2;

    lift::RunOptions o2;
    o2.until_ea = kSentinel;
    o2.max_insns = 20000;
    const lift::RunResult r2 = m.run(o2);
    g_current_case = "families-run";
    LIFT_CHECK_EQ_U32(r2.ea, kSentinel);

    auto res = [&](std::uint32_t off) { return m.mem().rd32(kRes2 + off); };

    g_current_case = "cursor";
    LIFT_CHECK_EQ_U32(res(R_SETCUR_OLD1), 0u);          // 初值：没有光标
    LIFT_CHECK_EQ_U32(res(R_SETCUR_OLD2), 0x00020002u);  // 返回的是**旧**光标（Win32 语义）
    LIFT_CHECK_EQ_U32(m.cpu().windows->cursor(), 0u);    // 第二次 SetCursor(0) 之后当前光标是 0

    g_current_case = "cursor-pos";
    LIFT_CHECK_EQ_U32(res(R_SETCURPOS), 1u);
    LIFT_CHECK_EQ_U32(res(R_GETCURPOS), 1u);
    LIFT_CHECK_EQ_I64(m.mem().rd32(kPoint), 320);
    LIFT_CHECK_EQ_I64(m.mem().rd32(kPoint + 4), 240);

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
    LIFT_CHECK_EQ_I64(m.mem().rd32(kMonitorInfo), 40);  // cbSize 原样保留
    LIFT_CHECK_EQ_I64(m.mem().rd32(kMonitorInfo + 4), 0);
    LIFT_CHECK_EQ_I64(m.mem().rd32(kMonitorInfo + 8), 0);
    LIFT_CHECK_EQ_I64(m.mem().rd32(kMonitorInfo + 12), 1280);
    LIFT_CHECK_EQ_I64(m.mem().rd32(kMonitorInfo + 16), 720);
    LIFT_CHECK_EQ_I64(m.mem().rd32(kMonitorInfo + 20), 0);  // rcWork = 屏幕（没有任务栏）
    LIFT_CHECK_EQ_I64(m.mem().rd32(kMonitorInfo + 28), 1280);
    LIFT_CHECK_EQ_I64(m.mem().rd32(kMonitorInfo + 32), 720);
    LIFT_CHECK_EQ_U32(m.mem().rd32(kMonitorInfo + 36), 1u);  // MONITORINFOF_PRIMARY

    g_current_case = "system-parameters";
    LIFT_CHECK_EQ_U32(res(R_SPI_GETFADE), 1u);
    LIFT_CHECK_EQ_U32(m.mem().rd32(kSpiOut), 0u);  // headless：没有选择淡入动画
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
        LIFT_CHECK(m.placeData(kRes3, zero.data(), zero.size(), &err));
        // 每个 GetRgnBox 的 LPRECT 落点都必须先提交（否则 shim 按不可写返回 ERROR）
        const std::uint32_t rect_slots[] = {kRect1, kRect4, kRect5, kRect6, kRect7, kRect8, kRect9};
        for (const std::uint32_t slot : rect_slots) {
            LIFT_CHECK(m.placeData(slot, zero.data(), 16, &err));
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
        LIFT_CHECK(m.placeData(kRect2, rc.data(), rc.size(), &err));
        // 椭圆包围盒 (0,0)-(20,20)
        std::vector<std::uint8_t> eb(16, 0);
        eb[8] = 20;
        eb[12] = 20;
        LIFT_CHECK(m.placeData(kRect3, eb.data(), eb.size(), &err));
        // L 形多边形：(0,0) (10,0) (10,5) (5,5) (5,10) (0,10)
        const std::int32_t pts[12] = {0, 0, 10, 0, 10, 5, 5, 5, 5, 10, 0, 10};
        std::vector<std::uint8_t> pb(48, 0);
        for (int i = 0; i < 12; ++i) {
            for (int k = 0; k < 4; ++k) {
                pb[static_cast<std::size_t>(i) * 4 + static_cast<std::size_t>(k)] =
                    static_cast<std::uint8_t>((static_cast<std::uint32_t>(pts[i]) >> (8 * k)) & 0xFFu);
            }
        }
        LIFT_CHECK(m.placeData(kPts, pb.data(), pb.size(), &err));
        std::vector<std::uint8_t> nulldata(0x100, 0);
        LIFT_CHECK(m.placeData(kRgnData, nulldata.data(), nulldata.size(), &err));
        LIFT_CHECK(m.placeData(kRgnData2, nulldata.data(), nulldata.size(), &err));
        std::vector<std::uint8_t> handles(0x20, 0);
        LIFT_CHECK(m.placeData(kHrgnA, handles.data(), handles.size(), &err));
    }

    Asm c(kCode3);
    auto gdi = [&](const char* name) { return stubOfIn(m, "gdi32", name); };
    auto ptIn = [&](std::uint32_t hrgn_slot, std::int32_t x, std::int32_t y, std::uint32_t out) {
        c.pushImm(static_cast<std::uint32_t>(y));
        c.pushImm(static_cast<std::uint32_t>(x));
        c.pushMem(hrgn_slot);
        c.callRel(gdi("PtInRegion"));
        c.storeEax(kRes3 + out);
    };
    auto createRect = [&](std::int32_t l, std::int32_t t, std::int32_t r, std::int32_t b,
                          std::uint32_t slot) {
        c.pushImm(static_cast<std::uint32_t>(b));
        c.pushImm(static_cast<std::uint32_t>(r));
        c.pushImm(static_cast<std::uint32_t>(t));
        c.pushImm(static_cast<std::uint32_t>(l));
        c.callRel(gdi("CreateRectRgn"));
        c.storeEax(slot);
    };
    auto getBox = [&](std::uint32_t hrgn_slot, std::uint32_t rect_ea, std::uint32_t out) {
        c.pushImm(rect_ea);
        c.pushMem(hrgn_slot);
        c.callRel(gdi("GetRgnBox"));
        c.storeEax(kRes3 + out);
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
    c.pushImm(kRect3);
    c.callRel(gdi("CreateEllipticRgnIndirect"));
    c.storeEax(kHrgnEllipse);
    getBox(kHrgnEllipse, kRect6, R_ELLIPSE_BOXTYPE);
    ptIn(kHrgnEllipse, 10, 10, R_ELLIPSE_CENTER);
    ptIn(kHrgnEllipse, 0, 0, R_ELLIPSE_CORNER);

    // ---- ④ 多边形（L 形，ALTERNATE 奇偶扫描线）：内点 / 缺口 / WINDING 明确失败 ----
    c.pushImm(1);  // ALTERNATE
    c.pushImm(6);
    c.pushImm(kPts);
    c.callRel(gdi("CreatePolygonRgn"));
    c.storeEax(kHrgnPoly);
    getBox(kHrgnPoly, kRect7, R_POLY_BOXTYPE);
    ptIn(kHrgnPoly, 2, 2, R_POLY_IN1);
    ptIn(kHrgnPoly, 7, 2, R_POLY_IN2);
    ptIn(kHrgnPoly, 7, 7, R_POLY_OUT);
    ptIn(kHrgnPoly, 2, 7, R_POLY_IN3);
    c.pushImm(2);  // WINDING（未实现 ⇒ NULL）
    c.pushImm(6);
    c.pushImm(kPts);
    c.callRel(gdi("CreatePolygonRgn"));
    c.storeEax(kRes3 + R_POLY_WINDING);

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
        c.pushImm(static_cast<std::uint32_t>(cc.mode));
        c.pushMem(kHrgnB);
        c.pushMem(kHrgnA);
        c.pushMem(kHrgnDst);
        c.callRel(gdi("CombineRgn"));
        c.storeEax(kRes3 + cc.type_out);
        ptIn(kHrgnDst, cc.in_x, cc.in_y, cc.in_out);
        ptIn(kHrgnDst, cc.out_x, cc.out_y, cc.out_out);
        if (cc.extra_x >= 0) ptIn(kHrgnDst, cc.extra_x, cc.extra_y, cc.extra_out);
    }

    // ---- ⑥ GetRegionData：需要字节数 / 缓冲不足 / 写成功（矩形与多边形各一次）----
    c.pushImm(0);
    c.pushImm(0);
    c.pushMem(kHrgnA);
    c.callRel(gdi("GetRegionData"));
    c.storeEax(kRes3 + R_DATA_PROBE);
    c.pushImm(kRgnData);
    c.pushImm(16);
    c.pushMem(kHrgnA);
    c.callRel(gdi("GetRegionData"));
    c.storeEax(kRes3 + R_DATA_SMALL);
    c.pushImm(kRgnData);
    c.pushImm(80);
    c.pushMem(kHrgnA);
    c.callRel(gdi("GetRegionData"));
    c.storeEax(kRes3 + R_DATA_FILL);
    c.pushImm(0);
    c.pushImm(0);
    c.pushMem(kHrgnPoly);
    c.callRel(gdi("GetRegionData"));
    c.storeEax(kRes3 + R_DATA_POLY_PROBE);
    c.pushImm(kRgnData2);
    c.pushImm(96);
    c.pushMem(kHrgnPoly);
    c.callRel(gdi("GetRegionData"));
    c.storeEax(kRes3 + R_DATA_POLY_FILL);

    // ---- ⑦ 窗口无效区：InvalidateRect → GetUpdateRgn 是同一块；ValidateRgn 之后为空 ----
    createRect(0, 0, 0, 0, kHrgnUpd);
    createRect(0, 0, 0, 0, kHrgnUpd2);
    c.pushImm(1);  // bErase
    c.pushImm(kRect2);
    c.pushMem(kHwndSlot);
    c.callRel(stubOf(m, "InvalidateRect"));
    c.storeEax(kRes3 + R_UPD_INV);
    c.pushImm(0);
    c.pushMem(kHrgnUpd);
    c.pushMem(kHwndSlot);
    c.callRel(stubOf(m, "GetUpdateRgn"));
    c.storeEax(kRes3 + R_UPD_GET);
    getBox(kHrgnUpd, kRect4, R_UPD_BOX);
    c.pushMem(kHrgnUpd);
    c.pushMem(kHwndSlot);
    c.callRel(stubOf(m, "ValidateRgn"));
    c.storeEax(kRes3 + R_UPD_VALIDATE);
    c.pushImm(0);
    c.pushMem(kHrgnUpd2);
    c.pushMem(kHwndSlot);
    c.callRel(stubOf(m, "GetUpdateRgn"));
    c.storeEax(kRes3 + R_UPD_AFTER_GET);
    getBox(kHrgnUpd2, kRect8, R_UPD_AFTER_BOX);
    // NULL 矩形 ⇒ 整个客户区（1280×720）
    c.pushImm(0);
    c.pushImm(0);
    c.pushMem(kHwndSlot);
    c.callRel(stubOf(m, "InvalidateRect"));
    c.storeEax(kRes3 + R_UPD_FULL);
    c.pushImm(0);
    c.pushMem(kHrgnUpd);
    c.pushMem(kHwndSlot);
    c.callRel(stubOf(m, "GetUpdateRgn"));
    c.storeEax(kRes3 + R_UPD_FULL_GET);
    getBox(kHrgnUpd, kRect9, R_UPD_FULL_BOX);
    // ValidateRect(NULL) ⇒ 整窗有效
    c.pushImm(0);
    c.pushMem(kHwndSlot);
    c.callRel(stubOf(m, "ValidateRect"));
    c.storeEax(kRes3 + R_UPD_CLEAR);
    c.pushImm(0);
    c.pushMem(kHrgnUpd2);
    c.pushMem(kHwndSlot);
    c.callRel(stubOf(m, "GetUpdateRgn"));
    c.storeEax(kRes3 + R_UPD_CLEARED);

    // ---- ⑧ DeleteObject 能删 region；删完 PtInRegion 按无效句柄返回 FALSE ----
    c.pushMem(kHrgnA);
    c.callRel(gdi("DeleteObject"));
    c.storeEax(kRes3 + R_DEL_OK);
    ptIn(kHrgnA, 5, 5, R_DEL_PT);
    c.ret();

    g_current_case = "region-code-fit";
    LIFT_CHECK(c.b.size() < 0x1000);  // 第三段代码必须落在 kCode3..kRes3 之间
    LIFT_CHECK(m.placeCode(kCode3, c.b.data(), c.b.size(), &err));
    LIFT_CHECK(m.prepareStack(&err));  // 第二阶段的 ret 已经用掉了哨兵 ⇒ 重新铺栈
    m.cpu().eip = kCode3;

    lift::RunOptions o3;
    o3.until_ea = kSentinel;
    o3.max_insns = 40000;
    const lift::RunResult r3 = m.run(o3);
    g_current_case = "region-run";
    LIFT_CHECK_EQ_U32(r3.ea, kSentinel);

    auto res3 = [&](std::uint32_t off) { return m.mem().rd32(kRes3 + off); };
    auto rectField = [&](std::uint32_t ea, int index) {
        return static_cast<std::int32_t>(m.mem().rd32(ea + static_cast<std::uint32_t>(index) * 4u));
    };

    g_current_case = "region-rect";
    const std::uint32_t hrgn_a = m.mem().rd32(kHrgnA);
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
    LIFT_CHECK(m.mem().rd32(kHrgnEmpty) != 0u);   // ★ 空矩形**也是**一个句柄（不是"没创建"）
    LIFT_CHECK_EQ_U32(res3(R_EMPTY_BOXTYPE), 1u);  // NULLREGION
    LIFT_CHECK_EQ_U32(res3(R_EMPTY_PT), 0u);       // 空区域里没有点
    LIFT_CHECK_EQ_I64(rectField(kRect5, 0), 0);    // 空区域包围盒 (0,0,0,0)
    LIFT_CHECK_EQ_I64(rectField(kRect5, 2), 0);
    LIFT_CHECK_EQ_I64(rectField(kRect5, 3), 0);

    g_current_case = "region-ellipse";
    LIFT_CHECK(m.mem().rd32(kHrgnEllipse) != 0u);
    LIFT_CHECK_EQ_U32(res3(R_ELLIPSE_BOXTYPE), 3u);  // COMPLEXREGION（多行）
    LIFT_CHECK_EQ_U32(res3(R_ELLIPSE_CENTER), 1u);   // 圆心在区域内
    LIFT_CHECK_EQ_U32(res3(R_ELLIPSE_CORNER), 0u);   // 包围盒角不在内切椭圆里
    LIFT_CHECK_EQ_I64(rectField(kRect6, 2), 20);     // 内切椭圆正好撑满包围盒
    LIFT_CHECK_EQ_I64(rectField(kRect6, 3), 20);

    g_current_case = "region-polygon";
    LIFT_CHECK(m.mem().rd32(kHrgnPoly) != 0u);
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
    LIFT_CHECK_EQ_U32(m.mem().rd32(kRgnData), 48u);      // dwSize
    LIFT_CHECK_EQ_U32(m.mem().rd32(kRgnData + 4), 1u);   // iType = RDH_RECTANGLES
    LIFT_CHECK_EQ_I64(static_cast<std::int32_t>(m.mem().rd32(kRgnData + 8)), 0);   // rcBound
    LIFT_CHECK_EQ_I64(static_cast<std::int32_t>(m.mem().rd32(kRgnData + 12)), 0);
    LIFT_CHECK_EQ_I64(static_cast<std::int32_t>(m.mem().rd32(kRgnData + 16)), 10);
    LIFT_CHECK_EQ_I64(static_cast<std::int32_t>(m.mem().rd32(kRgnData + 20)), 10);
    LIFT_CHECK_EQ_I64(static_cast<std::int32_t>(m.mem().rd32(kRgnData + 32)), 0);  // RECT[0]
    LIFT_CHECK_EQ_I64(static_cast<std::int32_t>(m.mem().rd32(kRgnData + 40)), 10);
    LIFT_CHECK_EQ_I64(static_cast<std::int32_t>(m.mem().rd32(kRgnData + 44)), 10);

    g_current_case = "region-data-roundtrip";
    {
        // ① 矩形区域：GetRegionData 的字节 → 解析回区域，必须**逐矩形相同**
        std::uint8_t buf[48] = {};
        m.mem().readBytes(kRgnData, buf, sizeof(buf));
        lift::GdiRegion back;
        LIFT_CHECK(lift::GdiRegion::parseRegionData(buf, sizeof(buf), &back));
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(back.size()), 1u);
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(back.type()), 2u);
        LIFT_CHECK(back.contains(0, 0));
        LIFT_CHECK(back.contains(9, 9));
        LIFT_CHECK(!back.contains(10, 5));
        LIFT_CHECK(!back.contains(5, 10));
        // ② 多边形区域：往返后与原对象**完全相等**（同一份规范化矩形表）
        const std::uint32_t hpoly = m.mem().rd32(kHrgnPoly);
        const lift::HandleEntry* entry = m.handles().get(hpoly);
        LIFT_CHECK(entry != nullptr && entry->kind == lift::HandleKind::GdiRegion);
        const std::uint32_t poly_bytes = res3(R_DATA_POLY_PROBE);
        LIFT_CHECK_EQ_U32(poly_bytes, 64u);  // 32 + 2×16
        LIFT_CHECK_EQ_U32(res3(R_DATA_POLY_FILL), 1u);
        std::uint8_t pbuf[64] = {};
        m.mem().readBytes(kRgnData2, pbuf, sizeof(pbuf));
        lift::GdiRegion pback;
        LIFT_CHECK(lift::GdiRegion::parseRegionData(pbuf, sizeof(pbuf), &pback));
        if (entry != nullptr && entry->payload != nullptr) {
            const auto* orig = static_cast<const lift::GdiRegion*>(entry->payload);
            LIFT_CHECK(pback == *orig);  // ★ 往返一致（矩形表逐项相等）
            LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(pback.size()), 2u);
        }
        // ③ 不合规的头必须被拒绝（⛔ 不"大概能读就当真"）
        std::uint8_t bad[48] = {};
        m.mem().readBytes(kRgnData, bad, sizeof(bad));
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
    LIFT_CHECK(m.handles().get(hrgn_a) == nullptr);  // 句柄项已释放
    LIFT_CHECK_EQ_U32(res3(R_DEL_PT), 0u);        // 之后 PtInRegion ⇒ FALSE（无效句柄）

    // =================================================================================
    // 第四阶段（2026-11-05 追加）：`MessageBoxA` 的 caption / text 必须按 CP932 → UTF-8 进日志。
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
        LIFT_CHECK(m.placeData(kMBCaption, capb.data(), capb.size(), &err));
        LIFT_CHECK(m.placeData(kMBText, txtb.data(), txtb.size(), &err));
        const std::uint8_t zeros4[4] = {};
        LIFT_CHECK(m.placeData(kMBResult, zeros4, sizeof(zeros4), &err));

        // 引擎 0x00406D90 的压栈次序：uType, lpCaption, lpText, hWnd
        Asm d(kCode4);
        d.pushImm(0x41u);  // uType（MB_OK | MB_ICONINFORMATION —— 引擎那里就是 0x41）
        d.pushImm(kMBCaption);
        d.pushImm(kMBText);
        d.pushImm(0x00020004u);  // hWnd（headless 里没有窗口；MessageBoxA 不会去查它）
        d.callRel(stubOf(m, "MessageBoxA"));
        d.storeEax(kMBResult);
        d.ret();
        LIFT_CHECK(m.placeCode(kCode4, d.b.data(), d.b.size(), &err));
        LIFT_CHECK(m.prepareStack(&err));

        StderrCapture cc;
        LIFT_CHECK(cc.begin());
        m.cpu().eip = kCode4;
        lift::RunOptions o4;
        o4.until_ea = kSentinel;
        o4.max_insns = 2000;
        const lift::RunResult r4 = m.run(o4);
        const std::string log = cc.end();

        g_current_case = "message-box-cp932-log-run";
        // ★ 把捕获到的那一行**回显**出来：它本身就是这条用例的证据（真机上它是弹给人看的），
        //   ctest 只在失败时显示它，直接跑二进制时能当场看见转码结果。
        std::fputs(log.c_str(), stderr);
        LIFT_CHECK_EQ_U32(r4.ea, kSentinel);
        // ① 返回值：0x41 = MB_OKCANCEL | MB_ICONINFORMATION ⇒ 默认键 = OK(1)；headless（没有 sink）
        //     ⇒ 立即返回默认值、不建窗口、不阻塞（`runtime/message_box.h` 的返回值表）。
        LIFT_CHECK_EQ_U32(m.mem().rd32(kMBResult), 1u);
        // ② 转码后的真实文本（UTF-8）+ 原始 type
        const std::string want_caption = std::string("caption=\"") + "エラー：DirectSound" + "\"";
        LIFT_CHECK(log.find(want_caption) != std::string::npos);
        const std::string want_text =
            std::string("text=\"") + "DirectSoundが使用できません\\r\\n音を出力出来ません" + "\"";
        LIFT_CHECK(log.find(want_text) != std::string::npos);
        LIFT_CHECK(log.find("type=0x00000041") != std::string::npos);
        // ★ 旧口径「⇒ 返回 IDOK(1)（headless 不建窗口）」是**历史**：现在按 uType 给值，
        //   而且下一行会明说"没有模态呈现后端 ⇒ 立即默认值"（headless 不阻塞的机械证据）。
        LIFT_CHECK(log.find("⇒ 默认键值 1（窗口档进宿主模态；headless 立即返回）") != std::string::npos);
        LIFT_CHECK(log.find("headless / 没有窗口 sink ⇒ 立即返回默认值 1（⛔ 不弹系统框、不阻塞）") !=
                   std::string::npos);
        // ③ 一行一条：正文里的 CRLF 被转义 ⇒ 日志里没有裸的 CRLF 跑进那行
        LIFT_CHECK(log.find("DirectSoundが使用できません\r\n") == std::string::npos);
    }

    // =================================================================================
    // 第五阶段（2026-11-13 用户裁决）：`imm32!ImmAssociateContext` 的 **hIMC != 0** 是条件 trap。
    // ★ 形态照 `tests/dispatch.cpp` 的 `unimplemented-is-loud`：摆一段 guest 代码，必须**响亮停**
    //   （`unimplemented_calls` 涨 1、`stop_why` = "unimplemented import"、⛔ 不跑到哨兵）。
    // ★ 修前红：这一臂曾经也是"返回 NULL + 继续跑"（无条件 no-op）⇒ 这里会跑到哨兵、计数不涨。
    // ★ 为什么 `reason` 是 `Trap` 而不是 `Unimplemented`：它是**已注册的 fn**（`addStub`）拒绝
    //   某个形态 ⇒ `Machine::run` 按 `had_impl == true` + `stop_kind == Trap` 归类（machine.cpp
    //   的三种停）；`Unimplemented` 只留给"注册表里根本没有 fn"的缺口。
    // =================================================================================
    g_current_case = "imm-associate-context-himc-traps";
    {
        const std::uint32_t imm_ea = stubOfIn(m, "imm32", "ImmAssociateContext");
        LIFT_CHECK_NE_U32(imm_ea, 0u);
        if (imm_ea != 0) {
            Asm tc(kCode5);
            tc.pushImm(0x0000ABCDu);  // hIMC != 0（真想把输入上下文装上去 ⇒ 本线不做 IME）
            tc.pushImm(0x00020004u);  // hwnd
            tc.callRel(imm_ea);
            tc.ret();                 // ★ 修前会走到这里（返回 NULL 继续跑）
            LIFT_CHECK(m.placeCode(kCode5, tc.b.data(), tc.b.size(), &err));
            LIFT_CHECK(m.prepareStack(&err));
            const std::uint32_t traps_before = m.cpu().shim.unimplemented_calls;
            m.cpu().eip = kCode5;
            lift::RunOptions o5;
            o5.until_ea = kSentinel;
            o5.max_insns = 1000;
            const lift::RunResult r5 = m.run(o5);
            LIFT_CHECK(r5.reason != lift::StopReason::UntilEa);  // ⛔ 不是"跑到哨兵"
            LIFT_CHECK(r5.reason == lift::StopReason::Trap);
            LIFT_CHECK(!r5.ok());
            LIFT_CHECK(!m.cpu().running);
            LIFT_CHECK(m.cpu().stop_kind == lift::HostStopKind::Trap);
            LIFT_CHECK(std::string(m.cpu().stop_why ? m.cpu().stop_why : "") == "unimplemented import");
            LIFT_CHECK_EQ_U32(m.cpu().shim.unimplemented_calls, traps_before + 1u);
            LIFT_CHECK(r5.detail.find("imm32!ImmAssociateContext") != std::string::npos);
        }
    }

    // =================================================================================
    // 第六阶段（2026-11-14，`REQ-01M7ATQ4XWSKPW1CKXAHQKNSA2`）：PeekMessage 过滤语义 + TranslateMessage
    //
    // ① `PeekMessageA` 的 `hWnd` / `wMsgFilterMin` / `wMsgFilterMax` **只影响"看哪一条"**：
    //    文档（<https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-peekmessagea>）
    //    的语义是"只取一条**匹配**的消息"，不匹配的消息**必须留在队列里**（FIFO / 不过滤掉）。
    //    修前：实现把不匹配的消息 `peek(&m, true)` **真取走** ⇒ 下面 `peek-filter-*` 三条当场红。
    // ② `TranslateMessage` 把 `WM_KEYDOWN` / `WM_SYSKEYDOWN` 翻成 `WM_CHAR` / `WM_SYSCHAR`
    //    （字符表 / 依据见 `shims/user32_window.cpp` 的 `charForVirtualKey` 注释）。
    //    修前：恒返回 1、不投字符消息 ⇒ 下面 `translate-keydown-char` 当场红。
    // ★ 判据全部走 **guest 代码调 shim 的公开接口**（⛔ 不调内部函数）：调用方看得见的结果才算合同。
    // ★ 每条用例之间**只经 `WindowManager` 的公开状态**（`queueSize` / `peek`）检查，⛔ 不假设内部实现。
    // =================================================================================
    // ★ 每段 guest 代码用一个**不同**的装载地址：`placeCode` 是宿主直写内存，**不经过 SMC 失效**
    //   ⇒ 在同一 EA 上换一段代码会命中上一次的解码块（实测：每段都在重跑第一段）。
    //   代码槽 0x400 一个，数据从 0x40B000 起，⛔ 互不重叠。
    constexpr std::uint32_t kCode6 = 0x00409000u;   // ① hwnd 过滤
    constexpr std::uint32_t kCode6b = 0x00409400u;  // ② min/max 过滤
    constexpr std::uint32_t kCode6c = 0x00409800u;  // ③ PM_NOREMOVE（两次窥视）
    constexpr std::uint32_t kCode6d = 0x00409C00u;  // ③ PM_NOREMOVE 之后的 PM_REMOVE
    constexpr std::uint32_t kCode6e = 0x0040A000u;  // ④ TranslateMessage 主臂
    constexpr std::uint32_t kCode6f = 0x0040A400u;  // ④ Shift
    constexpr std::uint32_t kCode6g = 0x0040A800u;  // ④ CapsLock
    constexpr std::uint32_t kCode6h = 0x0040AC00u;  // ④ CapsLock + Shift
    constexpr std::uint32_t kRes6 = 0x0040B000u;    // 结果槽（0x100 = 64 个 dword）
    constexpr std::uint32_t kMsg6A = 0x0040B100u;   // MSG（28 字节）
    constexpr std::uint32_t kMsg6B = 0x0040B140u;
    constexpr std::uint32_t kMsg6C = 0x0040B180u;
    constexpr std::uint32_t kMsg6D = 0x0040B1C0u;
    constexpr std::uint32_t kMsg6E = 0x0040B200u;
    constexpr std::uint32_t kMsg6F = 0x0040B240u;
    constexpr std::uint32_t kHwnd2Slot = 0x0040B280u;  // 第二个窗口的 HWND

    g_current_case = "peek-setup";
    {
        // 前几阶段留下过 `WM_QUIT` 虚拟项（`PostQuitMessage`）⇒ 先清空，过滤用例的起点必须是空队列。
        lift::WinMessage drained;
        while (m.cpu().windows->peek(&drained, true)) {
        }
        std::vector<std::uint8_t> z6(0x40, 0);
        LIFT_CHECK(m.placeData(kRes6, z6.data(), 0x100, &err));
        const std::uint32_t msg_slots[] = {kMsg6A, kMsg6B, kMsg6C, kMsg6D, kMsg6E, kMsg6F};
        for (const std::uint32_t slot : msg_slots) {
            LIFT_CHECK(m.placeData(slot, z6.data(), z6.size(), &err));
        }
        LIFT_CHECK(m.placeData(kHwnd2Slot, z6.data(), 4, &err));
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(m.cpu().windows->queueSize()), 0u);
    }

    // ---- ① hwnd 过滤：队列里只有 B 的消息 ⇒ `PeekMessageA(hwnd=A)` 返回 0，且 B 的消息**仍在队列** ----
    g_current_case = "peek-filter-keeps-messages";
    {
        Asm c6(kCode6);
        // 第二个窗口 B（同一个窗口类 / 同一个 WndProc；CreateWindowExA 只同步发 WM_CREATE，不进队列）
        c6.pushImm(0);            // lpParam
        c6.pushImm(0);            // hInstance
        c6.pushImm(0);            // hMenu
        c6.pushImm(0);            // parent
        c6.pushImm(764);          // height
        c6.pushImm(1286);         // width
        c6.pushImm(0);            // y
        c6.pushImm(0);            // x
        c6.pushImm(0x90CB0000u);  // style（与主窗口同形）
        c6.pushImm(kTitle);
        c6.pushImm(kClassName);
        c6.pushImm(0);            // exstyle
        c6.callRel(stubOf(m, "CreateWindowExA"));
        c6.storeEax(kHwnd2Slot);
        // PostMessageA(B, 0x0402, 0x55, 0)
        c6.pushImm(0);
        c6.pushImm(0x55u);
        c6.pushImm(0x0402u);
        c6.pushMem(kHwnd2Slot);
        c6.callRel(stubOf(m, "PostMessageA"));
        // PeekMessageA(&msgA, A, 0, 0, PM_REMOVE) ⇒ **0**（不匹配的那条不许被取走）
        c6.pushImm(1);
        c6.pushImm(0);
        c6.pushImm(0);
        c6.pushMem(kHwndSlot);
        c6.pushImm(kMsg6A);
        c6.callRel(stubOf(m, "PeekMessageA"));
        c6.storeEax(kRes6);
        // 随后 PeekMessageA(&msgB, B, 0, 0, PM_REMOVE) ⇒ 1，内容是**同一条**
        c6.pushImm(1);
        c6.pushImm(0);
        c6.pushImm(0);
        c6.pushMem(kHwnd2Slot);
        c6.pushImm(kMsg6B);
        c6.callRel(stubOf(m, "PeekMessageA"));
        c6.storeEax(kRes6 + 4);
        c6.ret();
        LIFT_CHECK(m.placeCode(kCode6, c6.b.data(), c6.b.size(), &err));
        LIFT_CHECK(m.prepareStack(&err));
        m.cpu().eip = kCode6;
        lift::RunOptions o6;
        o6.until_ea = kSentinel;
        o6.max_insns = 20000;
        const lift::RunResult r6 = m.run(o6);
        LIFT_CHECK_EQ_U32(r6.ea, kSentinel);

        auto res6 = [&](std::uint32_t off) { return m.mem().rd32(kRes6 + off); };
        const std::uint32_t hwnd2 = m.mem().rd32(kHwnd2Slot);
        LIFT_CHECK(hwnd2 != 0);
        LIFT_CHECK(hwnd2 != hwnd);
        // ★ 修前的实现会把 B 的那条在 `PeekMessageA(A)` 里取走 ⇒ res6(0) 仍是 0（骗过第一条断言），
        //   但 res6(4) 会变 0 ⇒ "消息还在队列"这件事由第二条断言当场证伪。
        LIFT_CHECK_EQ_U32(res6(0), 0u);
        LIFT_CHECK_EQ_U32(res6(4), 1u);
        LIFT_CHECK_EQ_U32(m.mem().rd32(kMsg6B + 0), hwnd2);
        LIFT_CHECK_EQ_U32(m.mem().rd32(kMsg6B + 4), 0x0402u);
        LIFT_CHECK_EQ_U32(m.mem().rd32(kMsg6B + 8), 0x55u);
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(m.cpu().windows->queueSize()), 0u);
    }

    // ---- ② min/max 过滤：队首在范围外、第二条在范围内 ⇒ 只取范围内那条，范围外的**仍在队首** ----
    g_current_case = "peek-filter-range";
    {
        Asm c6(kCode6b);
        // PostMessageA(A, 0x0401, 0x66, 0)：**队首**，不在 [0x0400, 0x0400]
        c6.pushImm(0);
        c6.pushImm(0x66u);
        c6.pushImm(0x0401u);
        c6.pushMem(kHwndSlot);
        c6.callRel(stubOf(m, "PostMessageA"));
        // PostMessageA(A, 0x0400, 0x77, 0)：在范围内，排在第二条
        c6.pushImm(0);
        c6.pushImm(0x77u);
        c6.pushImm(0x0400u);
        c6.pushMem(kHwndSlot);
        c6.callRel(stubOf(m, "PostMessageA"));
        // PeekMessageA(&msgA, A, 0x0400, 0x0400, PM_REMOVE) ⇒ 1 + 0x0400（**跳过**队首的那条）
        c6.pushImm(1);
        c6.pushImm(0x0400u);
        c6.pushImm(0x0400u);
        c6.pushMem(kHwndSlot);
        c6.pushImm(kMsg6A);
        c6.callRel(stubOf(m, "PeekMessageA"));
        c6.storeEax(kRes6);
        // 无过滤 PeekMessageA(&msgB, A, 0, 0, PM_REMOVE) ⇒ 1 + 0x0401（队首那条**没被吞**、顺序不变）
        c6.pushImm(1);
        c6.pushImm(0);
        c6.pushImm(0);
        c6.pushMem(kHwndSlot);
        c6.pushImm(kMsg6B);
        c6.callRel(stubOf(m, "PeekMessageA"));
        c6.storeEax(kRes6 + 4);
        c6.ret();
        LIFT_CHECK(m.placeCode(kCode6b, c6.b.data(), c6.b.size(), &err));
        LIFT_CHECK(m.prepareStack(&err));
        m.cpu().eip = kCode6b;
        lift::RunOptions o6;
        o6.until_ea = kSentinel;
        o6.max_insns = 20000;
        const lift::RunResult r6 = m.run(o6);
        LIFT_CHECK_EQ_U32(r6.ea, kSentinel);

        auto res6 = [&](std::uint32_t off) { return m.mem().rd32(kRes6 + off); };
        LIFT_CHECK_EQ_U32(res6(0), 1u);
        LIFT_CHECK_EQ_U32(m.mem().rd32(kMsg6A + 4), 0x0400u);
        LIFT_CHECK_EQ_U32(m.mem().rd32(kMsg6A + 8), 0x77u);
        // ★ 修前的实现会先把队首那条 `peek(true)` 取走 ⇒ 这里拿到 0（队列里已经没有了）。
        LIFT_CHECK_EQ_U32(res6(4), 1u);
        LIFT_CHECK_EQ_U32(m.mem().rd32(kMsg6B + 4), 0x0401u);
        LIFT_CHECK_EQ_U32(m.mem().rd32(kMsg6B + 8), 0x66u);
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(m.cpu().windows->queueSize()), 0u);
    }

    // ---- ③ PM_NOREMOVE 只窥视：同一队列项可以被**连续两次**看到，真正取走才少一条 ----
    g_current_case = "peek-noremove-keeps";
    {
        Asm c6(kCode6c);
        c6.pushImm(0);
        c6.pushImm(0x88u);
        c6.pushImm(0x0403u);
        c6.pushMem(kHwndSlot);
        c6.callRel(stubOf(m, "PostMessageA"));
        // 两次 PM_NOREMOVE 都要返回 1（同一项，没被第一次取走）
        c6.pushImm(0);  // PM_NOREMOVE
        c6.pushImm(0);
        c6.pushImm(0);
        c6.pushMem(kHwndSlot);
        c6.pushImm(kMsg6A);
        c6.callRel(stubOf(m, "PeekMessageA"));
        c6.storeEax(kRes6);
        c6.pushImm(0);  // PM_NOREMOVE
        c6.pushImm(0);
        c6.pushImm(0);
        c6.pushMem(kHwndSlot);
        c6.pushImm(kMsg6B);
        c6.callRel(stubOf(m, "PeekMessageA"));
        c6.storeEax(kRes6 + 4);
        c6.ret();
        LIFT_CHECK(m.placeCode(kCode6c, c6.b.data(), c6.b.size(), &err));
        LIFT_CHECK(m.prepareStack(&err));
        m.cpu().eip = kCode6c;
        lift::RunOptions o6;
        o6.until_ea = kSentinel;
        o6.max_insns = 20000;
        const lift::RunResult r6 = m.run(o6);
        LIFT_CHECK_EQ_U32(r6.ea, kSentinel);

        auto res6 = [&](std::uint32_t off) { return m.mem().rd32(kRes6 + off); };
        LIFT_CHECK_EQ_U32(res6(0), 1u);
        LIFT_CHECK_EQ_U32(res6(4), 1u);
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(m.cpu().windows->queueSize()), 1u);  // ⛔ 没被 pop

        // 第二次：PM_REMOVE 才真的取走
        Asm c7(kCode6d);
        c7.pushImm(1);  // PM_REMOVE
        c7.pushImm(0);
        c7.pushImm(0);
        c7.pushMem(kHwndSlot);
        c7.pushImm(kMsg6A);
        c7.callRel(stubOf(m, "PeekMessageA"));
        c7.storeEax(kRes6 + 8);
        c7.ret();
        LIFT_CHECK(m.placeCode(kCode6d, c7.b.data(), c7.b.size(), &err));
        LIFT_CHECK(m.prepareStack(&err));
        m.cpu().eip = kCode6d;
        lift::RunOptions o7;
        o7.until_ea = kSentinel;
        o7.max_insns = 2000;
        const lift::RunResult r7 = m.run(o7);
        LIFT_CHECK_EQ_U32(r7.ea, kSentinel);
        LIFT_CHECK_EQ_U32(res6(8), 1u);
        LIFT_CHECK_EQ_U32(m.mem().rd32(kMsg6A + 4), 0x0403u);
        LIFT_CHECK_EQ_U32(m.mem().rd32(kMsg6A + 8), 0x88u);
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(m.cpu().windows->queueSize()), 0u);
    }

    // ---- ④ TranslateMessage：WM_KEYDOWN ⇒ WM_CHAR（wParam = 字符、lParam 沿用按键消息的位） ----
    //
    // 覆盖：`VK_A`（Shift / CapsLock 两种大小写来源）· `VK_RETURN` ⇒ `\r` · `WM_SYSKEYDOWN` ⇒ `WM_SYSCHAR`
    // · **未覆盖的键**（`VK_ESCAPE`）不投字符消息（`TranslateMessage` 仍按文档返回非零）。
    // ★ 真机泵的顺序：先 `PeekMessage(PM_REMOVE)` 把按键消息取出来，再 `TranslateMessage(&msg)`。
    g_current_case = "translate-keydown-char";
    {
        auto emitKeyToChar = [&](Asm& c8, std::uint32_t key_msg, std::uint32_t vk, std::uint32_t scancode,
                                 std::uint32_t in_ea, std::uint32_t out_ea, std::uint32_t res_off,
                                 std::uint32_t char_msg) {
            c8.pushImm(1u | (scancode << 16));  // lParam：repeat=1 | scancode<<16
            c8.pushImm(vk);
            c8.pushImm(key_msg);
            c8.pushMem(kHwndSlot);
            c8.callRel(stubOf(m, "PostMessageA"));
            // PeekMessageA(&in, A, 0, 0, PM_REMOVE) ⇒ 1
            c8.pushImm(1);
            c8.pushImm(0);
            c8.pushImm(0);
            c8.pushMem(kHwndSlot);
            c8.pushImm(in_ea);
            c8.callRel(stubOf(m, "PeekMessageA"));
            c8.storeEax(kRes6 + res_off);
            // TranslateMessage(&in) ⇒ 文档：按键消息无论翻译与否都返回非零
            c8.pushImm(in_ea);
            c8.callRel(stubOf(m, "TranslateMessage"));
            c8.storeEax(kRes6 + res_off + 4);
            // PeekMessageA(&out, A, char_msg, char_msg, PM_REMOVE) ⇒ 1（只查字符消息）
            c8.pushImm(1);
            c8.pushImm(char_msg);
            c8.pushImm(char_msg);
            c8.pushMem(kHwndSlot);
            c8.pushImm(out_ea);
            c8.callRel(stubOf(m, "PeekMessageA"));
            c8.storeEax(kRes6 + res_off + 8);
        };

        // Shift / CapsLock 从**已有按键状态表**读（`WindowManager::setKeyDown` —— 与 GetAsyncKeyState 同源）
        m.cpu().windows->setKeyDown(0x10u, false);  // VK_SHIFT
        m.cpu().windows->setKeyDown(0x14u, false);  // VK_CAPITAL

        Asm c8(kCode6e);
        emitKeyToChar(c8, 0x0100u, 0x41u, 0x1Eu, kMsg6A, kMsg6B, 0, 0x0102u);          // VK_A ⇒ 'a'
        emitKeyToChar(c8, 0x0100u, 0x0Du, 0x1Cu, kMsg6C, kMsg6D, 12, 0x0102u);         // VK_RETURN ⇒ '\r'
        emitKeyToChar(c8, 0x0104u, 0x41u, 0x1Eu, kMsg6E, kMsg6F, 24, 0x0106u);         // WM_SYSKEYDOWN ⇒ WM_SYSCHAR
        // 未覆盖的键（VK_ESCAPE）：TranslateMessage 返回非零，但**不投** WM_CHAR
        c8.pushImm(1u | (0x01u << 16));
        c8.pushImm(0x1Bu);
        c8.pushImm(0x0100u);
        c8.pushMem(kHwndSlot);
        c8.callRel(stubOf(m, "PostMessageA"));
        c8.pushImm(1);
        c8.pushImm(0);
        c8.pushImm(0);
        c8.pushMem(kHwndSlot);
        c8.pushImm(kMsg6A);
        c8.callRel(stubOf(m, "PeekMessageA"));  // 取走 ESC 的 keydown（结果不重要）
        c8.pushImm(kMsg6A);
        c8.callRel(stubOf(m, "TranslateMessage"));
        c8.storeEax(kRes6 + 36);
        c8.pushImm(1);  // PM_REMOVE：队列里应**没有** WM_CHAR ⇒ 0
        c8.pushImm(0);
        c8.pushImm(0);
        c8.pushMem(kHwndSlot);
        c8.pushImm(kMsg6A);
        c8.callRel(stubOf(m, "PeekMessageA"));
        c8.storeEax(kRes6 + 40);
        c8.ret();
        LIFT_CHECK(m.placeCode(kCode6e, c8.b.data(), c8.b.size(), &err));
        LIFT_CHECK(m.prepareStack(&err));
        m.cpu().eip = kCode6e;
        lift::RunOptions o8;
        o8.until_ea = kSentinel;
        o8.max_insns = 20000;
        const lift::RunResult r8 = m.run(o8);
        LIFT_CHECK_EQ_U32(r8.ea, kSentinel);

        auto res6 = [&](std::uint32_t off) { return m.mem().rd32(kRes6 + off); };
        // VK_A ⇒ 'a'
        LIFT_CHECK_EQ_U32(res6(0), 1u);
        LIFT_CHECK_EQ_U32(res6(4), 1u);
        LIFT_CHECK_EQ_U32(res6(8), 1u);
        LIFT_CHECK_EQ_U32(m.mem().rd32(kMsg6B + 0), hwnd);
        LIFT_CHECK_EQ_U32(m.mem().rd32(kMsg6B + 4), 0x0102u);  // WM_CHAR
        LIFT_CHECK_EQ_U32(m.mem().rd32(kMsg6B + 8), 0x61u);    // 'a'
        // lParam：重复计数 / scancode 位沿用按键消息（0x001E0001）
        LIFT_CHECK_EQ_U32(m.mem().rd32(kMsg6B + 12), 0x001E0001u);

        // VK_RETURN ⇒ '\r'
        LIFT_CHECK_EQ_U32(res6(12), 1u);
        LIFT_CHECK_EQ_U32(res6(16), 1u);
        LIFT_CHECK_EQ_U32(res6(20), 1u);
        LIFT_CHECK_EQ_U32(m.mem().rd32(kMsg6D + 4), 0x0102u);
        LIFT_CHECK_EQ_U32(m.mem().rd32(kMsg6D + 8), 0x0Du);
        LIFT_CHECK_EQ_U32(m.mem().rd32(kMsg6D + 12), 0x001C0001u);

        // WM_SYSKEYDOWN ⇒ WM_SYSCHAR（同一张表、同一个字符）
        LIFT_CHECK_EQ_U32(res6(24), 1u);
        LIFT_CHECK_EQ_U32(res6(28), 1u);
        LIFT_CHECK_EQ_U32(res6(32), 1u);
        LIFT_CHECK_EQ_U32(m.mem().rd32(kMsg6F + 4), 0x0106u);
        LIFT_CHECK_EQ_U32(m.mem().rd32(kMsg6F + 8), 0x61u);

        // 未覆盖的键：不投 WM_CHAR（保持修前的"没有字符消息"行为），但返回值仍按文档非零
        LIFT_CHECK_EQ_U32(res6(36), 1u);
        LIFT_CHECK_EQ_U32(res6(40), 0u);
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(m.cpu().windows->queueSize()), 0u);

        // ★ 每段代码的 `callRel` 位移是**相对装载地址**的 ⇒ 同一份字节搬到另一个 EA 会指向别的桩
        //   （实测：搬到 +0x400 之后 call 到了不存在的桩 EA ⇒ decode-error）。每个槽都按自己的 base 重编。
        auto buildOneKeyAsm = [&](std::uint32_t base) {
            Asm a(base);
            emitKeyToChar(a, 0x0100u, 0x41u, 0x1Eu, kMsg6A, kMsg6B, 0, 0x0102u);
            a.ret();
            return a;
        };

        // Shift 按下 ⇒ 'A'（状态从**同一份**按键表读；⛔ 不新开一份）
        m.cpu().windows->setKeyDown(0x10u, true);
        Asm cs = buildOneKeyAsm(kCode6f);
        LIFT_CHECK(m.placeCode(kCode6f, cs.b.data(), cs.b.size(), &err));
        LIFT_CHECK(m.prepareStack(&err));
        m.cpu().eip = kCode6f;
        lift::RunOptions os;
        os.until_ea = kSentinel;
        os.max_insns = 20000;
        const lift::RunResult rs = m.run(os);
        LIFT_CHECK_EQ_U32(rs.ea, kSentinel);
        LIFT_CHECK_EQ_U32(res6(8), 1u);
        LIFT_CHECK_EQ_U32(m.mem().rd32(kMsg6B + 8), 0x41u);  // 'A'
        m.cpu().windows->setKeyDown(0x10u, false);

        // CapsLock 按下 ⇒ 'A'；CapsLock + Shift ⇒ 'a'（XOR，与 Windows 的 WM_CHAR 一致）
        m.cpu().windows->setKeyDown(0x14u, true);
        Asm cg = buildOneKeyAsm(kCode6g);
        LIFT_CHECK(m.placeCode(kCode6g, cg.b.data(), cg.b.size(), &err));
        LIFT_CHECK(m.prepareStack(&err));
        m.cpu().eip = kCode6g;
        const lift::RunResult rc = m.run(os);
        LIFT_CHECK_EQ_U32(rc.ea, kSentinel);
        LIFT_CHECK_EQ_U32(res6(8), 1u);
        LIFT_CHECK_EQ_U32(m.mem().rd32(kMsg6B + 8), 0x41u);  // CapsLock ⇒ 'A'

        m.cpu().windows->setKeyDown(0x10u, true);
        Asm ch = buildOneKeyAsm(kCode6h);
        LIFT_CHECK(m.placeCode(kCode6h, ch.b.data(), ch.b.size(), &err));
        LIFT_CHECK(m.prepareStack(&err));
        m.cpu().eip = kCode6h;
        const lift::RunResult rcs = m.run(os);
        LIFT_CHECK_EQ_U32(rcs.ea, kSentinel);
        LIFT_CHECK_EQ_U32(res6(8), 1u);
        LIFT_CHECK_EQ_U32(m.mem().rd32(kMsg6B + 8), 0x61u);  // CapsLock + Shift ⇒ 'a'
        m.cpu().windows->setKeyDown(0x10u, false);
        m.cpu().windows->setKeyDown(0x14u, false);
    }

    // =================================================================================
    // 第七阶段（2026-12-03 追加）：7 个**动态 `GetProcAddress` 未登记名**补成显式 shim。
    //   ★ 依据：`docs/03-emulator/residual-api/imports.md` §4 —— 这 7 个名字今天返回
    //     `0 + ERROR_PROC_NOT_FOUND(127)`（静默回落），而真机上它们都会成功。
    //   ★ 改前红：本阶段全部断言在"未登记"时红（`GetProcAddress` = 0 + 127 / 实现找不到）。
    //   ★ 判据（会红）：
    //     ① 两个模块 `LoadLibraryA` 后逐个名字 `GetProcAddress` 非 0、`last_error` 不再是 127；
    //     ② 真调用 7 个实现：返回值 / 出参 / 日志是**显式失败或 headless 真值**（⛔ 不假成功）；
    //     ③ 负控：未登记名仍 0+127；`dwmapi` 仍不可装载（0+126）。
    //   ⛔ 本阶段不写剪贴板、不依赖 GPU。
    // =================================================================================
    g_current_case = "dyn-imports-setup";
    {
        const std::vector<std::uint8_t> scratch(0x400, 0);
        LIFT_CHECK(m.placeData(kDynScratch, scratch.data(), scratch.size(), &err));

        // ---- ⓪ 无窗口口径：新开一台 bare 机器（⛔ 不破坏本夹具里已建的窗口）----
        //   GetActiveWindow / GetLastActivePopup 在**没有任何窗口**时必须是 0（与主窗口口径一致）。
        {
            lift::Machine bare;
            std::string berr;
            g_current_case = "dyn-active-window-none";
            LIFT_CHECK(bare.initBare(&berr));
            LIFT_CHECK(bare.prepareStack(&berr));
            lift::registerUser32WindowShims(bare.shims());
            LIFT_CHECK(bare.shims().find("user32", "GetActiveWindow") != nullptr);
            LIFT_CHECK(bare.shims().find("user32", "GetLastActivePopup") != nullptr);
            LIFT_CHECK_EQ_U32(callShimDirect(bare, "user32", "GetActiveWindow", {}), 0u);
            LIFT_CHECK_EQ_U32(callShimDirect(bare, "user32", "GetLastActivePopup", {0u}), 0u);
        }

        // ---- ① LoadLibrary + GetProcAddress：7 个名字逐个非 0、错误码不再是 127 ----
        g_current_case = "dyn-load-library";
        const std::uint32_t user32_h =
            callShimDirect(m, "kernel32", "LoadLibraryA", {scratchAscii(m, "user32.dll")});
        const std::uint32_t oleaut32_h =
            callShimDirect(m, "kernel32", "LoadLibraryA", {scratchAscii(m, "oleaut32.dll")});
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
                m.cpu().shim.last_error = 0;
                const std::uint32_t ea = callShimDirect(
                    m, "kernel32", "GetProcAddress", {p.module, scratchAscii(m, p.name)});
                LIFT_CHECK_NE_U32(ea, 0u);
                LIFT_CHECK_NE_U32(m.cpu().shim.last_error, 127u);
            }

            // 负控：未登记名必须仍走 0 + 127（⛔ 不是被"任何名字都给你一个 thunk"糊过去）
            g_current_case = "dyn-negative-unregistered";
            m.cpu().shim.last_error = 0;
            LIFT_CHECK_EQ_U32(callShimDirect(m, "kernel32", "GetProcAddress",
                                             {user32_h, scratchAscii(m, "DefinitelyNotAnExport")}),
                              0u);
            LIFT_CHECK_EQ_U32(m.cpu().shim.last_error, 127u);
        }

        // 负控：dwmapi 不在可装载表 ⇒ LoadLibraryA 先失败（0 + 126），GetProcAddress 根本不执行。
        g_current_case = "dyn-negative-dwmapi";
        m.cpu().shim.last_error = 0;
        LIFT_CHECK_EQ_U32(
            callShimDirect(m, "kernel32", "LoadLibraryA", {scratchAscii(m, "dwmapi.dll")}), 0u);
        LIFT_CHECK_EQ_U32(m.cpu().shim.last_error, 126u);
        // ★ 两名字没有登记在任何模块下（模块不可装载 ⇒ 根本走不到 GetProcAddress）；这里只钉
        //   "不会有人为了绕过 dwmapi 的不可装载而把它挂到 user32 下"。
        LIFT_CHECK(m.shims().find("dwmapi", "DwmIsCompositionEnabled") == nullptr);
        LIFT_CHECK(m.shims().find("dwmapi", "DwmEnableComposition") == nullptr);

        // ---- ② 真调用：活动窗口 / popup（有主窗口 ⇒ 主窗口 HWND）----
        g_current_case = "dyn-active-window-main";
        const std::uint32_t primary = m.cpu().windows->primaryWindow();
        LIFT_CHECK_NE_U32(primary, 0u);
        LIFT_CHECK(m.shims().find("user32", "GetActiveWindow") != nullptr);
        LIFT_CHECK(m.shims().find("user32", "GetLastActivePopup") != nullptr);
        LIFT_CHECK_EQ_U32(callShimDirect(m, "user32", "GetActiveWindow", {}), primary);
        LIFT_CHECK_EQ_U32(callShimDirect(m, "user32", "GetLastActivePopup", {primary}), primary);

        // ---- ② 真调用：window station / user object（headless ⇒ 0 + ERROR_INVALID_HANDLE(6)）----
        g_current_case = "dyn-window-station";
        for (std::uint32_t i = 0; i < 4; ++i) m.mem().wr32(kDynUoiBuf + i * 4u, 0xAAAAAAAAu);
        m.mem().wr32(kDynUoiLen, 0xBBBBBBBBu);
        std::uint32_t station = 0;
        std::uint32_t uoi_zero = 0;
        std::uint32_t uoi_fake = 0;
        std::string log_station;
        m.cpu().shim.last_error = 0;
        {
            StderrCapture cc;
            LIFT_CHECK(cc.begin());
            station = callShimDirect(m, "user32", "GetProcessWindowStation", {});
            // ★ 立刻断言：否则后面的 UOI 也会写 6，station 坏掉时仍会绿。
            LIFT_CHECK_EQ_U32(m.cpu().shim.last_error, 6u);
            uoi_zero = callShimDirect(m, "user32", "GetUserObjectInformationW",
                                      {0u, 2u, kDynUoiBuf, 16u, kDynUoiLen});
            uoi_fake = callShimDirect(m, "user32", "GetUserObjectInformationW",
                                      {0x00020004u, 2u, kDynUoiBuf, 16u, kDynUoiLen});
            log_station = cc.end();
        }
        LIFT_CHECK_EQ_U32(station, 0u);
        LIFT_CHECK_EQ_U32(uoi_zero, 0u);
        LIFT_CHECK_EQ_U32(uoi_fake, 0u);
        LIFT_CHECK_EQ_U32(m.cpu().shim.last_error, 6u);
        // ⛔ 不写假数据：出参缓冲 / lpnLengthNeeded 必须保持哨兵（没有被"编造的名字/长度"覆盖）
        LIFT_CHECK_EQ_U32(m.mem().rd32(kDynUoiBuf), 0xAAAAAAAAu);
        LIFT_CHECK_EQ_U32(m.mem().rd32(kDynUoiLen), 0xBBBBBBBBu);
        LIFT_CHECK(log_station.find("GetProcessWindowStation") != std::string::npos);
        LIFT_CHECK(log_station.find("headless") != std::string::npos);
        LIFT_CHECK(log_station.find("ERROR_INVALID_HANDLE") != std::string::npos);

        // ---- ② 真调用：oleaut32 的两个类型库加载必须**明确失败**（⛔ 不返回假成功）----
        g_current_case = "dyn-oleaut32-fail";
        m.mem().wr32(kDynOutA, 0xDEADBEEFu);
        m.mem().wr32(kDynOutB, 0xDEADBEEFu);
        for (std::uint32_t i = 0; i < 4; ++i) m.mem().wr32(kDynGuid + i * 4u, 0u);
        scratchWide(m, kDynLibName, u"C:\\fixture\\missing.tlb");
        std::uint32_t ltl = 0;
        std::uint32_t lrl = 0;
        std::string log_ole;
        {
            StderrCapture cc;
            LIFT_CHECK(cc.begin());
            ltl = callShimDirect(m, "oleaut32", "LoadTypeLib", {kDynLibName, kDynOutA});
            lrl = callShimDirect(m, "oleaut32", "LoadRegTypeLib",
                                 {kDynGuid, 0x0001u, 0x0000u, 0x0409u, kDynOutB});
            log_ole = cc.end();
        }
        LIFT_CHECK_EQ_U32(ltl, 0x8002801Du);  // TYPE_E_LIBNOTREGISTERED
        LIFT_CHECK_EQ_U32(lrl, 0x8002801Du);
        LIFT_CHECK_EQ_U32(m.mem().rd32(kDynOutA), 0u);  // 空输出（⛔ 不返回假 ITypeLib）
        LIFT_CHECK_EQ_U32(m.mem().rd32(kDynOutB), 0u);
        LIFT_CHECK(log_ole.find("LoadTypeLib") != std::string::npos);
        LIFT_CHECK(log_ole.find("LoadRegTypeLib") != std::string::npos);
        LIFT_CHECK(log_ole.find("TYPE_E_LIBNOTREGISTERED") != std::string::npos);

        // ---- ② 真调用：MessageBoxW（UTF-16 文本；headless ⇒ 默认键值 + 日志）----
        g_current_case = "dyn-messageboxw";
        scratchWide(m, kDynText, u"DirectSoundが使用できません\r\n音を出力出来ません");
        scratchWide(m, kDynCaption, u"エラー：DirectSound");
        std::uint32_t mb = 0;
        std::string log_mb;
        {
            StderrCapture cc;
            LIFT_CHECK(cc.begin());
            mb = callShimDirect(m, "user32", "MessageBoxW",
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

    return finish("user32-window");
}
