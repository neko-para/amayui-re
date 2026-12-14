// emulator-lift · user32 窗口 / 消息泵（P0；headless）
//
// ★ 用户口径（2026-11-04）：先 headless 窗口，但**消息泵语义完整**。
//   `CreateWindowExA` 不建 SDL 窗口；窗口句柄 / 客户区 / 消息队列由 `runtime/host_window` 管。
// ★ 回调：WndProc 是 guest 代码，shim 通过 `GuestCallStack` 交还控制权（见 runtime/guest_call.h）。
//   `SendMessage` / `DispatchMessage` / `UpdateWindow` / `DestroyWindow` 都是“shim → guest → shim”。
// ★ P0 只做启动到 DDraw 之前需要的子集；region / 输入 / SDL 后端在 M2b。
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "core/clock.h"  // GetAsyncKeyState 的采样计数要 guest 时钟（noteInputSample）
#include "core/cp932.h"
#include "core/guest_call.h"
#include "core/host_services.h"
// ★ AOT v13 / S4a+S4b：WndProc 回调生产者（`DispatchMessageA` 是 S4a；`CreateWindowExA` /
//   `DestroyWindow` / `ShowWindow` / `UpdateWindow` / `SendMessageA` 是 S4b）走**同步调用**
//   （`@lift_call_guest_sync`）。⚠ 这只依赖 AOT 的 proto 原语；OFF 构建 / 没有生成物的消费方
//   `guestSyncAvailable()` 为假 ⇒ 共用 helper 直接返回 false ⇒ 本文件保持旧路（`GuestCallStack`）。
#include "aot/lift_abi.h"
#include "win32-obj/host_stop.h"
#include "win32-obj/host_thread_gate.h"
#include "win32-obj/host_window.h"
#include "win32-obj/input.h"
#include "host/message_box.h"
#include "host/present.h"
#include "core/region.h"
#include "core/seh.h"  // ★ S4a：同步调用 status 3 ⇒ `cpu.eip = kSehDispatchEa`（SEH 泵的唯一入口）
#include "core/x86.h"
#include "win32-shim/register.h"

namespace lift {
namespace {

constexpr std::uint32_t kWmNull = 0x0000;
constexpr std::uint32_t kWmCreate = 0x0001;
constexpr std::uint32_t kWmDestroy = 0x0002;
constexpr std::uint32_t kWmMove = 0x0003;
constexpr std::uint32_t kWmSize = 0x0005;
constexpr std::uint32_t kWmActivate = 0x0006;
constexpr std::uint32_t kWmSetFocus = 0x0007;
constexpr std::uint32_t kWmPaint = 0x000F;
constexpr std::uint32_t kWmClose = 0x0010;
constexpr std::uint32_t kWmQuit = 0x0012;
constexpr std::uint32_t kWmEraseBkgnd = 0x0014;
constexpr std::uint32_t kWmShowWindow = 0x0018;
constexpr std::uint32_t kWmSetCursor = 0x0020;
constexpr std::uint32_t kWmGetMinMaxInfo = 0x0024;
constexpr std::uint32_t kWmNcCreate = 0x0081;
constexpr std::uint32_t kWmTimer = 0x0113;
constexpr std::uint32_t kWmKeyDown = 0x0100;
constexpr std::uint32_t kWmKeyUp = 0x0101;
constexpr std::uint32_t kWmChar = 0x0102;
constexpr std::uint32_t kWmSysKeyDown = 0x0104;
constexpr std::uint32_t kWmSysKeyUp = 0x0105;
constexpr std::uint32_t kWmSysChar = 0x0106;

constexpr std::uint32_t kPmNoRemove = 0x0000u;
constexpr std::uint32_t kPmRemove = 0x0001u;

constexpr std::int32_t kGwlWndProc = -4;
constexpr std::int32_t kGwlStyle = -16;
constexpr std::int32_t kGwlExStyle = -20;
constexpr std::int32_t kGwlUserData = -21;

// 窗口 style 的两个判据位（Win32 SDK 的 `winuser.h`；`WS_CAPTION = WS_BORDER | WS_DLGFRAME`）。
// ★ 用途只有一处：`CreateWindowExA` 判"guest 的占满屏形态"。引擎的全屏主窗口 style = 0x90000000
//   （无 `WS_CAPTION` / 无 `WS_CHILD`），窗口态 = 0x90CB0000（有 `WS_CAPTION` + `WS_VISIBLE`）。
constexpr std::uint32_t kWsCaption = 0x00C00000u;
constexpr std::uint32_t kWsChild = 0x40000000u;

// WNDCLASSEXA (x86) 布局
constexpr std::uint32_t kClassStyle = 4;
constexpr std::uint32_t kClassProc = 8;
constexpr std::uint32_t kClassName = 40;

std::uint32_t readRect(X86& cpu, std::uint32_t ea, std::int32_t* l, std::int32_t* t, std::int32_t* r,
                       std::int32_t* b) {
    if (!ea || !cpu.mem->committed(ea, 16)) return 0;
    *l = static_cast<std::int32_t>(cpu.mem->rd32(ea));
    *t = static_cast<std::int32_t>(cpu.mem->rd32(ea + 4));
    *r = static_cast<std::int32_t>(cpu.mem->rd32(ea + 8));
    *b = static_cast<std::int32_t>(cpu.mem->rd32(ea + 12));
    return 1;
}

void writeRect(X86& cpu, std::uint32_t ea, std::int32_t l, std::int32_t t, std::int32_t r, std::int32_t b) {
    if (!ea) return;
    cpu.mem->wr32(ea, static_cast<std::uint32_t>(l));
    cpu.mem->wr32(ea + 4, static_cast<std::uint32_t>(t));
    cpu.mem->wr32(ea + 8, static_cast<std::uint32_t>(r));
    cpu.mem->wr32(ea + 12, static_cast<std::uint32_t>(b));
}

HostWindow* requireWindow(X86& cpu, std::uint32_t hwnd, const char* api) {
    if (!cpu.windows) shimAbort("user32", api, "cpu.windows 为空（Machine 没装配窗口管理器）");
    HostWindow* w = cpu.windows->find(hwnd);
    if (!w) shimAbort("user32", api, "窗口句柄 0x%08X 不存在", hwnd);
    return w;
}

std::uint32_t defWindowProcHost(std::uint32_t hwnd, std::uint32_t msg, std::uint32_t wparam,
                                std::uint32_t lparam) {
    (void)hwnd;
    (void)wparam;
    (void)lparam;
    switch (msg) {
        case kWmNcCreate: return 1;
        case kWmEraseBkgnd: return 1;
        case kWmSetCursor: return 1;
        case kWmGetMinMaxInfo: return 0;
        case kWmClose: return 0;
        case kWmPaint: return 0;
        default: return 0;
    }
}

// 启动一次 WndProc 调用。`cleanup` = 发起 shim 的返回清理字节（4 + argc*4）。
bool startWndProc(X86& cpu, std::uint32_t hwnd, std::uint32_t msg, std::uint32_t wparam,
                  std::uint32_t lparam, std::uint32_t cleanup, const char* api, GuestContinuation cont,
                  std::string* err) {
    HostWindow* w = cpu.windows ? cpu.windows->find(hwnd) : nullptr;
    if (!w || w->proc == 0) {
        if (err) *err = "窗口没有 guest WndProc";
        return false;
    }
    if (!cpu.calls) {
        if (err) *err = "cpu.calls 为空";
        return false;
    }
    std::vector<std::uint32_t> args{hwnd, msg, wparam, lparam};
    return cpu.calls->start(cpu, w->proc, args, cleanup, api ? api : "WndProc", std::move(cont), err);
}

void finishShim(ShimCall& call, bool started) {
    if (started) call.take_control = true;
}

// ★ AOT v13 / S4a+S4b（设计 §13.3.4）：把 WndProc 跑到它**自己的 `ret`**（同步调用）。
//   共用骨架：窗口 / proc 可用性 → 接缝可用性 → 哨兵 → `callGuestSync`；Normal 的宿主续延
//   （返回值 / 副作用）由调用方 `on_normal(cpu, call, r)` 做，**只有 Normal 才做**。
//   返回 true = 已处理（Normal / Stop / SEH / 改道都已写进 `call` / `cpu`）⇒ 调用方直接 return；
//   返回 false = **结构性**不可用（OFF 构建 / 没有生成物 / 没有桩页）⇒ 调用方保持旧路
//   （`GuestCallStack` 的 resume 风格）。
//   ⛔ 这不是"入口判据失败 ⇒ 静默回退"：callee 不是 D-ABI 入口时 `@lift_call_guest_sync`
//   自己**响亮停并点名 EA**（`@lift_proto_sync_not_dabi`），本函数拿到的是 `Stop`。
//   ⛔ 取得哨兵后 `callGuestSync` 仍返回 `Unavailable` = 运行期前置失败（栈不足 / 回调帧未提交 /
//   `cpu.calls==nullptr` / 帧登记失败）⇒ **响亮停并点名 api**，⛔ 不静默落回旧路（复审 S4b-①）。
template <typename NormalFn>
bool wndProcSyncCall(X86& cpu, std::uint32_t hwnd, std::uint32_t msg, std::uint32_t wparam,
                     std::uint32_t lparam, const char* api, ShimCall& call, NormalFn&& on_normal) {
    HostWindow* w = cpu.windows ? cpu.windows->find(hwnd) : nullptr;
    if (!w || w->proc == 0) return false;
    // ★ 复审 P0：接缝 = 链接期符号。没有生成物（OFF / 测试）⇒ 原语合法缺席，**先**挡掉：
    //   ⛔ 不再白占一个哨兵桩槽（复审 S4b-⑥），也不打周期日志。
    if (!proto::guestSyncAvailable()) return false;
    const char* why = nullptr;
    const std::uint32_t sentinel = proto::guestSyncSentinel(cpu, &why);
    if (sentinel == 0) {
        // 没有桩页 / 没有注册表 ⇒ 原语结构上不可用（⛔ 不写死字面量；旧路仍然正确）。
        // ⛔ 不打周期日志（每次 WndProc 生产者一行会违反"默认档不许有周期性输出"）：
        //   OFF 构建靠 `off-sha` 的生成物指纹 + 本文件的旧路代码保证；ON 构建靠 `sync-call` 计数。
        (void)why;
        return false;
    }
    const std::uint32_t args[4] = {hwnd, msg, wparam, lparam};
    const proto::GuestSyncResult r = proto::callGuestSync(cpu, api, w->proc, sentinel, args, 4);
    switch (r.kind) {
        case proto::GuestSyncKind::Unavailable: {
            // ★ 复审 S4b-①：结构性缺席已经在上面返回 false（合法走旧路）。走到这里说明原语
            //   在场、哨兵已发出，但 `callGuestSync` 的运行期前置条件失败（栈不够 / 帧未提交 /
            //   帧登记失败 / cpu.calls==nullptr）⇒ 响亮停，⛔ 不装作"没有同步原语"退回 resume。
            cpu.running = false;
            cpu.stop_kind = HostStopKind::Trap;
            static thread_local char why_buf[192];
            std::snprintf(why_buf, sizeof(why_buf),
                          "proto-dabi: WndProc 同步调用（%s）在取得哨兵后返回 Unavailable"
                          "（运行期前置失败：栈不足 / 帧登记失败）⇒ 响亮停",
                          api);
            cpu.stop_why = why_buf;
            call.result = 0;
            call.take_control = false;
            std::fprintf(stderr, "[sync-call] ⛔ %s\n", why_buf);
            return true;
        }
        case proto::GuestSyncKind::Normal:
            // 9 槽（含 ESP = 入口值）已回写 `cpu`；invokePrepared 按 Normal 弹参 + 写 eip。
            // 宿主续延（返回值 / 副作用）**只有 Normal 才做**。
            call.take_control = false;
            on_normal(cpu, call, r);
            return true;
        case proto::GuestSyncKind::Stop:
            // 停因在 `cpu.stop_why` / `stop_kind`（IR / runtime 写的）；与旧口径一致地弹参 + 写 eip。
            call.result = 0;
            call.take_control = false;
            return true;
        case proto::GuestSyncKind::Seh:
            // §6.1：调用点必须**立即**交给 SEH 泵 ⇒ 显式写派发哨兵（`ShimOutcome::Seh` 的唯一来源）。
            call.take_control = true;
            cpu.eip = kSehDispatchEa;
            call.result = 0;
            return true;
        case proto::GuestSyncKind::Redirect:
        case proto::GuestSyncKind::Bail:
            // 回调没有正常返回 / `ret` 到了别处：**原样上行**（⛔ 不吞），宿主从 next 继续。
            call.take_control = true;
            cpu.eip = r.next;
            call.result = 0;
            return true;
    }
    return false;
}

// ★ AOT v13 / S4a：`DispatchMessageA` 的 WndProc 同步调用（结果 = 回调 EAX）。
bool dispatchWndProcSync(X86& cpu, std::uint32_t hwnd, std::uint32_t msg, std::uint32_t wparam,
                         std::uint32_t lparam, ShimCall& call) {
    return wndProcSyncCall(
        cpu, hwnd, msg, wparam, lparam, "DispatchMessageA/WndProc", call,
        [](X86&, ShimCall& c, const proto::GuestSyncResult& r) { c.result = r.eax; });
}

// ---- 窗口类 / 创建 / 销毁 ----
void shimRegisterClassExA(X86& cpu, ShimCall& call) {
    if (hostThreadGate(cpu, HostGateClass::HostQueue, "RegisterClassExA") == HostGateDecision::LoudStop) {
        call.result = 0;
        return;
    }
    const std::uint32_t cls = call.u32(0);
    if (!cls || !cpu.mem->committed(cls, 0x30)) {
        cpu.shim.last_error = 87;
        call.result = 0;
        shimLog("user32", "RegisterClassExA", "WNDCLASSEXA 指针无效 ⇒ 0 + 87");
        return;
    }
    const std::uint32_t style = cpu.mem->rd32(cls + kClassStyle);
    const std::uint32_t proc = cpu.mem->rd32(cls + kClassProc);
    const std::string name = cpu.mem->readCString(cpu.mem->rd32(cls + kClassName));
    const std::uint32_t atom = cpu.windows->registerClass(name, proc, style);
    shimLog("user32", "RegisterClassExA", "class=\"%s\" proc=%08X ⇒ atom=%08X（headless）", name.c_str(), proc,
            atom);
    call.result = atom;
}

void shimCreateWindowExA(X86& cpu, ShimCall& call) {
    if (hostThreadGate(cpu, HostGateClass::HostQueue, "CreateWindowExA") == HostGateDecision::LoudStop) {
        call.result = 0;
        return;
    }
    const std::uint32_t exstyle = call.u32(0);
    const std::string cls = call.str(1);
    const std::string title = call.str(2);
    const std::uint32_t style = call.u32(3);
    const int x = call.i32(4);
    const int y = call.i32(5);
    const int w = call.i32(6);
    const int h = call.i32(7);
    const std::uint32_t menu = call.u32(9);
    const std::uint32_t param = call.u32(11);
    const std::uint32_t hwnd = cpu.windows->createWindow(cls, style, exstyle, x, y, w, h, menu);
    HostWindow* win = cpu.windows->find(hwnd);
    if (win) win->userdata = param;
    shimLog("user32", "CreateWindowExA",
            "class=\"%s\" style=%08X %dx%d ⇒ hwnd=%08X（headless；客户区 %dx%d；title=\"%s\"）", cls.c_str(), style,
            w, h, hwnd, win ? win->client_w : 0, win ? win->client_h : 0, title.c_str());
    // ★ **全屏（borderless）的建窗同步点**：这是唯一能按 guest 给的窗口 style 判"占满屏形态"的时刻。
    //   位置必须在 `startWndProc` **之前**：`startWndProc` 只铺 WM_CREATE 的续延（shim 到底后
    //   `take_control`），WM_CREATE 跑在续延里，而那条路还有"WM_CREATE 返 -1 ⇒ destroyWindow"
    //   的分支（窗口可能已被销毁）。切宿主形态**不改** guest 可见几何（`HostWindow.client_w/h` 不动，
    //   `GetClientRect` 走虚拟值）⇒ 放在"之前"没有代价。
    //   判据：只认**主窗口**（第一个未销毁窗口）且**不是子窗口**（`WS_CHILD`）。
    //   ⛔ 不用 `style != 0` 当"顶层主窗口"判据：`WS_CHILD` 控件也非零且没有 `WS_CAPTION`。
    if (win != nullptr) {
        const bool is_primary = (hwnd == cpu.windows->primaryWindow());
        if (is_primary && (style & kWsChild) == 0) {
            // 无 `WS_CAPTION` ⇒ 引擎的占满屏形态（全屏 = borderless 覆盖显示器，虚拟屏仍是 1280×720）。
            const bool fullscreen = (style & kWsCaption) == 0;
            if (HostServices* host = hostOf(cpu); host != nullptr && host->presenter().hasSink()) {
                if (!host->presenter().sink()->setGuestWindowMode(fullscreen)) {
                    shimLogWarn("user32", "CreateWindowExA", "guest 形态 %s 未能应用到宿主窗口",
                                fullscreen ? "fullscreen" : "windowed");
                }
            }
        }
    }
    if (win && win->proc != 0) {
        // 真实 Win32：CreateWindowEx 同步发 WM_NCCREATE / WM_CREATE。P0 只发 WM_CREATE
        // （WM_NCCREATE 的 CREATESTRUCT 尚未建模；本作 WndProc 对两者都走 DefWindowProc）。
        // ★ S4b：同步可用 ⇒ WM_CREATE 已在宿主 C++ 栈里跑完；Normal 才执行 `-1 ⇒ destroyWindow`
        //   / 返回 hwnd 的续延（⛔ 不在公共分支做副作用；回调后不再用回调前的 `win` 指针）。
        if (wndProcSyncCall(cpu, hwnd, kWmCreate, 0, 0, "CreateWindowExA/WM_CREATE", call,
                            [hwnd](X86& c, ShimCall& cl, const proto::GuestSyncResult& r) {
                                if (r.eax == 0xFFFFFFFFu) {
                                    if (c.windows) c.windows->destroyWindow(hwnd);
                                    cl.result = 0;
                                } else {
                                    cl.result = hwnd;
                                }
                            })) {
            return;
        }
        std::string err;
        const bool started = startWndProc(
            cpu, hwnd, kWmCreate, 0, 0, 4u + call.stdcall_bytes, "CreateWindowExA/WM_CREATE",
            [hwnd](X86& c, std::uint32_t result, std::uint32_t* out) {
                if (result == 0xFFFFFFFFu) {
                    if (c.windows) c.windows->destroyWindow(hwnd);
                    *out = 0;
                } else {
                    *out = hwnd;
                }
                return true;
            },
            &err);
        if (!started) shimAbort("user32", "CreateWindowExA", "启动 WM_CREATE 失败：%s", err.c_str());
        finishShim(call, true);
        return;
    }
    call.result = hwnd;
}

void shimDestroyWindow(X86& cpu, ShimCall& call) {
    const std::uint32_t hwnd = call.u32(0);
    if (hostThreadGate(cpu, HostGateClass::HostQueue, "DestroyWindow") == HostGateDecision::LoudStop) {
        call.result = 0;
        return;
    }
    HostWindow* w = requireWindow(cpu, hwnd, "DestroyWindow");
    const bool has_proc = w->proc != 0;
    if (has_proc) {
        // ★ S4b：Normal 才在回调返回后销毁窗口并置 1（⛔ 非 Normal 不销毁；旧路保留为 fallback）。
        if (wndProcSyncCall(cpu, hwnd, kWmDestroy, 0, 0, "DestroyWindow/WM_DESTROY", call,
                            [hwnd](X86& c, ShimCall& cl, const proto::GuestSyncResult&) {
                                if (c.windows) c.windows->destroyWindow(hwnd);
                                cl.result = 1;
                            })) {
            return;
        }
        std::string err;
        const bool started = startWndProc(
            cpu, hwnd, kWmDestroy, 0, 0, 4u + call.stdcall_bytes, "DestroyWindow/WM_DESTROY",
            [hwnd, &cpu](X86&, std::uint32_t, std::uint32_t* out) {
                if (cpu.windows) cpu.windows->destroyWindow(hwnd);
                *out = 1;
                return true;
            },
            &err);
        if (!started) shimAbort("user32", "DestroyWindow", "启动 WM_DESTROY 失败：%s", err.c_str());
        finishShim(call, true);
        return;
    }
    cpu.windows->destroyWindow(hwnd);
    call.result = 1;
}

void shimShowWindow(X86& cpu, ShimCall& call) {
    if (hostThreadGate(cpu, HostGateClass::HostQueue, "ShowWindow") == HostGateDecision::LoudStop) {
        call.result = 0;
        return;
    }
    HostWindow* w = requireWindow(cpu, call.u32(0), "ShowWindow");
    const std::uint32_t cmd = call.u32(1);
    const bool old = w->visible;
    w->visible = cmd != 0;
    shimLog("user32", "ShowWindow", "hwnd=%08X cmd=%u ⇒ visible=%d（headless）", w->hwnd, cmd, w->visible ? 1 : 0);
    if (w->proc != 0 && cmd != 0) {
        // 真实 Win32：ShowWindow 会发 WM_SIZE（本 P0 不发 WM_SHOWWINDOW / WM_MOVE）。
        const std::uint32_t lparam = (static_cast<std::uint32_t>(static_cast<std::uint16_t>(w->client_h)) << 16) |
                                     static_cast<std::uint16_t>(w->client_w);
        // ★ S4b：Normal 结果 = **回调前**的 old（忽略回调 EAX）；只有 Normal 才这么写结果。
        if (wndProcSyncCall(cpu, w->hwnd, kWmSize, 0, lparam, "ShowWindow/WM_SIZE", call,
                            [old](X86&, ShimCall& cl, const proto::GuestSyncResult&) {
                                cl.result = old ? 1u : 0u;
                            })) {
            return;
        }
        std::string err;
        const bool started = startWndProc(
            cpu, w->hwnd, kWmSize, 0, lparam, 4u + call.stdcall_bytes, "ShowWindow/WM_SIZE",
            [old](X86&, std::uint32_t, std::uint32_t* out) {
                *out = old ? 1u : 0u;
                return true;
            },
            &err);
        if (!started) shimAbort("user32", "ShowWindow", "启动 WM_SIZE 失败：%s", err.c_str());
        finishShim(call, true);
        return;
    }
    call.result = old ? 1 : 0;
}

void shimUpdateWindow(X86& cpu, ShimCall& call) {
    const std::uint32_t hwnd = call.u32(0);
    if (hostThreadGate(cpu, HostGateClass::HostQueue, "UpdateWindow") == HostGateDecision::LoudStop) {
        call.result = 0;
        return;
    }
    HostWindow* w = requireWindow(cpu, hwnd, "UpdateWindow");
    if (!w->dirty) {
        call.result = 1;
        return;
    }
    if (w->proc == 0) {
        cpu.windows->validateAll(*w);
        call.result = 1;
        return;
    }
    // ★ S4b：只有 Normal 才在回调返回后 validateAll（重新 find：回调可能销毁窗口）+ 置 1。
    if (wndProcSyncCall(cpu, hwnd, kWmPaint, 0, 0, "UpdateWindow/WM_PAINT", call,
                        [hwnd](X86& c, ShimCall& cl, const proto::GuestSyncResult&) {
                            // 真机：BeginPaint/EndPaint 在 WM_PAINT 里把无效区清空。
                            if (HostWindow* ww = c.windows ? c.windows->find(hwnd) : nullptr)
                                c.windows->validateAll(*ww);
                            cl.result = 1;
                        })) {
        return;
    }
    std::string err;
    const bool started = startWndProc(
        cpu, hwnd, kWmPaint, 0, 0, 4u + call.stdcall_bytes, "UpdateWindow/WM_PAINT",
        [hwnd, &cpu](X86&, std::uint32_t, std::uint32_t* out) {
            // 真机：BeginPaint/EndPaint 在 WM_PAINT 里把无效区清空。
            if (HostWindow* ww = cpu.windows->find(hwnd)) cpu.windows->validateAll(*ww);
            *out = 1;
            return true;
        },
        &err);
    if (!started) shimAbort("user32", "UpdateWindow", "启动 WM_PAINT 失败：%s", err.c_str());
    finishShim(call, true);
}

void shimDefWindowProcA(X86& cpu, ShimCall& call) {
    (void)cpu;
    const std::uint32_t hwnd = call.u32(0);
    const std::uint32_t msg = call.u32(1);
    call.result = defWindowProcHost(hwnd, msg, call.u32(2), call.u32(3));
}

// ---- 窗口状态 ----
void shimGetClientRect(X86& cpu, ShimCall& call) {
    if (hostThreadGate(cpu, HostGateClass::HostQueue, "GetClientRect") == HostGateDecision::LoudStop) {
        call.result = 0;
        return;
    }
    HostWindow* w = requireWindow(cpu, call.u32(0), "GetClientRect");
    writeRect(cpu, call.u32(1), 0, 0, w->client_w, w->client_h);
    call.result = 1;
}

void shimGetWindowRect(X86& cpu, ShimCall& call) {
    if (hostThreadGate(cpu, HostGateClass::HostQueue, "GetWindowRect") == HostGateDecision::LoudStop) {
        call.result = 0;
        return;
    }
    HostWindow* w = requireWindow(cpu, call.u32(0), "GetWindowRect");
    writeRect(cpu, call.u32(1), w->x, w->y, w->x + w->outer_w, w->y + w->outer_h);
    call.result = 1;
}

void shimClientToScreen(X86& cpu, ShimCall& call) {
    if (hostThreadGate(cpu, HostGateClass::HostQueue, "ClientToScreen") == HostGateDecision::LoudStop) {
        call.result = 0;
        return;
    }
    HostWindow* w = requireWindow(cpu, call.u32(0), "ClientToScreen");
    std::int32_t l, t, r, b;
    if (!readRect(cpu, call.u32(1), &l, &t, &r, &b)) {
        call.result = 0;
        return;
    }
    writeRect(cpu, call.u32(1), l + w->x, t + w->y, r + w->x, b + w->y);
    call.result = 1;
}

void shimScreenToClient(X86& cpu, ShimCall& call) {
    if (hostThreadGate(cpu, HostGateClass::HostQueue, "ScreenToClient") == HostGateDecision::LoudStop) {
        call.result = 0;
        return;
    }
    HostWindow* w = requireWindow(cpu, call.u32(0), "ScreenToClient");
    std::int32_t l, t, r, b;
    if (!readRect(cpu, call.u32(1), &l, &t, &r, &b)) {
        call.result = 0;
        return;
    }
    writeRect(cpu, call.u32(1), l - w->x, t - w->y, r - w->x, b - w->y);
    call.result = 1;
}

void shimSetWindowPos(X86& cpu, ShimCall& call) {
    if (hostThreadGate(cpu, HostGateClass::HostQueue, "SetWindowPos") == HostGateDecision::LoudStop) {
        call.result = 0;
        return;
    }
    HostWindow* w = requireWindow(cpu, call.u32(0), "SetWindowPos");
    const std::uint32_t flags = call.u32(6);
    if (!(flags & 0x0002u)) {  // SWP_NOMOVE
        w->x = call.i32(1);
        w->y = call.i32(2);
    }
    if (!(flags & 0x0001u)) {  // SWP_NOSIZE
        w->outer_w = call.i32(3);
        w->outer_h = call.i32(4);
        WindowManager::clientSizeFor(w->style, w->outer_w, w->outer_h, &w->client_w, &w->client_h);
    }
    // ★ 真机：移动 / 改变尺寸会把整个客户区标成无效（随后由 WM_PAINT 重画）。
    //   这里走**无效区**（`dirty` 是它的镜像），不再单独写 `dirty`（⛔ 一处真一处假）。
    cpu.windows->invalidateRect(*w, nullptr);
    shimLog("user32", "SetWindowPos", "hwnd=%08X pos=%d,%d size=%dx%d flags=%08X（headless；不主动发 WM_SIZE）",
            w->hwnd, w->x, w->y, w->outer_w, w->outer_h, flags);
    call.result = 1;
}

void shimGetWindowLongA(X86& cpu, ShimCall& call) {
    if (hostThreadGate(cpu, HostGateClass::HostQueue, "GetWindowLongA") == HostGateDecision::LoudStop) {
        call.result = 0;
        return;
    }
    HostWindow* w = requireWindow(cpu, call.u32(0), "GetWindowLongA");
    const std::int32_t idx = call.i32(1);
    switch (idx) {
        case kGwlStyle: call.result = w->style; break;
        case kGwlExStyle: call.result = w->exstyle; break;
        case kGwlUserData: call.result = w->userdata; break;
        case kGwlWndProc: call.result = w->proc; break;
        default:
            shimLog("user32", "GetWindowLongA", "nIndex=%d 未建模 ⇒ 0", idx);
            call.result = 0;
            break;
    }
}

void shimSetWindowLongA(X86& cpu, ShimCall& call) {
    if (hostThreadGate(cpu, HostGateClass::HostQueue, "SetWindowLongA") == HostGateDecision::LoudStop) {
        call.result = 0;
        return;
    }
    HostWindow* w = requireWindow(cpu, call.u32(0), "SetWindowLongA");
    const std::int32_t idx = call.i32(1);
    const std::uint32_t value = call.u32(2);
    std::uint32_t prev = 0;
    switch (idx) {
        case kGwlStyle: prev = w->style; w->style = value; break;
        case kGwlExStyle: prev = w->exstyle; w->exstyle = value; break;
        case kGwlUserData: prev = w->userdata; w->userdata = value; break;
        case kGwlWndProc: prev = w->proc; w->proc = value; break;
        default:
            shimLog("user32", "SetWindowLongA", "nIndex=%d 未建模 ⇒ 返回值 0", idx);
            break;
    }
    WindowManager::clientSizeFor(w->style, w->outer_w, w->outer_h, &w->client_w, &w->client_h);
    call.result = prev;
}

void shimGetWindowPlacement(X86& cpu, ShimCall& call) {
    if (hostThreadGate(cpu, HostGateClass::HostQueue, "GetWindowPlacement") == HostGateDecision::LoudStop) {
        call.result = 0;
        return;
    }
    HostWindow* w = requireWindow(cpu, call.u32(0), "GetWindowPlacement");
    const std::uint32_t ea = call.u32(1);
    if (!ea || !cpu.mem->committed(ea, 44)) {
        call.result = 0;
        return;
    }
    cpu.mem->wr32(ea, 44);
    cpu.mem->wr32(ea + 4, 0);
    cpu.mem->wr32(ea + 8, 1);  // SW_SHOWNORMAL
    cpu.mem->wr32(ea + 12, static_cast<std::uint32_t>(-1));
    cpu.mem->wr32(ea + 16, static_cast<std::uint32_t>(-1));
    cpu.mem->wr32(ea + 20, static_cast<std::uint32_t>(-1));
    cpu.mem->wr32(ea + 24, static_cast<std::uint32_t>(-1));
    writeRect(cpu, ea + 28, w->x, w->y, w->x + w->outer_w, w->y + w->outer_h);
    call.result = 1;
}

void shimInvalidateRect(X86& cpu, ShimCall& call) {
    if (hostThreadGate(cpu, HostGateClass::HostQueue, "InvalidateRect") == HostGateDecision::LoudStop) {
        call.result = 0;
        return;
    }
    HostWindow* w = requireWindow(cpu, call.u32(0), "InvalidateRect");
    const std::uint32_t ea = call.u32(1);
    RegionRect rc;
    if (ea != 0) {
        if (!cpu.mem->committed(ea, 16)) {
            shimLog("user32", "InvalidateRect", "lprc 0x%08X 不可读 ⇒ FALSE（Win32 失败值）", ea);
            call.result = 0;
            return;
        }
        rc.left = static_cast<std::int32_t>(cpu.mem->rd32(ea));
        rc.top = static_cast<std::int32_t>(cpu.mem->rd32(ea + 4));
        rc.right = static_cast<std::int32_t>(cpu.mem->rd32(ea + 8));
        rc.bottom = static_cast<std::int32_t>(cpu.mem->rd32(ea + 12));
    }
    // ★ `lpRect == NULL` ⇒ 整个客户区；否则矩形是**客户区坐标**。`bErase` 只影响 BeginPaint 的
    //   背景擦除（本模拟器没有背景刷 ⇒ 不建模），⛔ 它**不**改变无效区本身。
    cpu.windows->invalidateRect(*w, ea != 0 ? &rc : nullptr);
    shimLog("user32", "InvalidateRect", "hwnd=%08X %s ⇒ 无效区 %zu 个矩形（dirty=%d）", w->hwnd,
            ea != 0 ? "矩形" : "整客户区", w->update_region.size(), w->dirty ? 1 : 0);
    call.result = 1;
}

void shimValidateRect(X86& cpu, ShimCall& call) {
    if (hostThreadGate(cpu, HostGateClass::HostQueue, "ValidateRect") == HostGateDecision::LoudStop) {
        call.result = 0;
        return;
    }
    HostWindow* w = requireWindow(cpu, call.u32(0), "ValidateRect");
    const std::uint32_t ea = call.u32(1);
    RegionRect rc;
    if (ea != 0) {
        if (!cpu.mem->committed(ea, 16)) {
            shimLog("user32", "ValidateRect", "lprc 0x%08X 不可读 ⇒ FALSE（Win32 失败值）", ea);
            call.result = 0;
            return;
        }
        rc.left = static_cast<std::int32_t>(cpu.mem->rd32(ea));
        rc.top = static_cast<std::int32_t>(cpu.mem->rd32(ea + 4));
        rc.right = static_cast<std::int32_t>(cpu.mem->rd32(ea + 8));
        rc.bottom = static_cast<std::int32_t>(cpu.mem->rd32(ea + 12));
    }
    cpu.windows->validateRect(*w, ea != 0 ? &rc : nullptr);
    shimLog("user32", "ValidateRect", "hwnd=%08X %s ⇒ 无效区 %zu 个矩形（dirty=%d）", w->hwnd,
            ea != 0 ? "矩形" : "整客户区", w->update_region.size(), w->dirty ? 1 : 0);
    call.result = 1;
}

// ---- 无效区（M2 · P4 / B7）：GetUpdateRgn 只读、ValidateRgn 减掉 ----
void shimGetUpdateRgn(X86& cpu, ShimCall& call) {
    if (hostThreadGate(cpu, HostGateClass::HostQueue, "GetUpdateRgn") == HostGateDecision::LoudStop) {
        call.result = 0;
        return;
    }
    HostWindow* w = requireWindow(cpu, call.u32(0), "GetUpdateRgn");
    const std::uint32_t hrgn = call.u32(1);
    if (cpu.handles == nullptr) shimAbort("user32", "GetUpdateRgn", "cpu.handles 为空（Machine 没装配）");
    HandleEntry* entry = cpu.handles->get(hrgn);
    if (entry == nullptr || entry->kind != HandleKind::GdiRegion || entry->payload == nullptr) {
        shimLog("user32", "GetUpdateRgn", "目标区域句柄 0x%08X 不是 region ⇒ ERROR", hrgn);
        call.result = static_cast<std::uint32_t>(kRgnError);
        return;
    }
    // ★ 返回的是**无效区的副本**（客户区坐标），且**不**改变窗口的无效区（真机语义）。
    *static_cast<GdiRegion*>(entry->payload) = w->update_region;
    // bErase（第 3 个参数）只在 BeginPaint 里生效 ⇒ 这里只记录不建模。
    call.result = static_cast<std::uint32_t>(w->update_region.type());
    shimLog("user32", "GetUpdateRgn", "hwnd=%08X rgn=0x%08X ⇒ %u（%zu 个矩形）", w->hwnd, hrgn,
            call.result, w->update_region.size());
}

void shimValidateRgn(X86& cpu, ShimCall& call) {
    if (hostThreadGate(cpu, HostGateClass::HostQueue, "ValidateRgn") == HostGateDecision::LoudStop) {
        call.result = 0;
        return;
    }
    HostWindow* w = requireWindow(cpu, call.u32(0), "ValidateRgn");
    const std::uint32_t hrgn = call.u32(1);
    if (hrgn == 0) {
        // NULL ⇒ 整个窗口有效（真机语义）
        cpu.windows->validateAll(*w);
        call.result = 1;
        return;
    }
    if (cpu.handles == nullptr) shimAbort("user32", "ValidateRgn", "cpu.handles 为空（Machine 没装配）");
    HandleEntry* entry = cpu.handles->get(hrgn);
    if (entry == nullptr || entry->kind != HandleKind::GdiRegion || entry->payload == nullptr) {
        shimLog("user32", "ValidateRgn", "区域句柄 0x%08X 不是 region ⇒ FALSE（Win32 失败值）", hrgn);
        call.result = 0;
        return;
    }
    cpu.windows->validateRegion(*w, *static_cast<const GdiRegion*>(entry->payload));
    call.result = 1;
    shimLog("user32", "ValidateRgn", "hwnd=%08X rgn=0x%08X ⇒ 无效区剩 %zu 个矩形（dirty=%d）", w->hwnd, hrgn,
            w->update_region.size(), w->dirty ? 1 : 0);
}

void shimGetSystemMetrics(X86& cpu, ShimCall& call) {
    (void)cpu;
    const std::int32_t idx = call.i32(0);
    switch (idx) {
        case 0: call.result = WindowManager::kScreenW; break;   // SM_CXSCREEN
        case 1: call.result = WindowManager::kScreenH; break;   // SM_CYSCREEN
        case 2: call.result = 17; break;                        // SM_CXVSCROLL
        case 3: call.result = 17; break;                        // SM_CYHSCROLL
        case 4: call.result = WindowManager::kCaption; break;   // SM_CYCAPTION
        case 5: call.result = 1; break;                         // SM_CXBORDER
        case 6: call.result = 1; break;                         // SM_CYBORDER
        case 7: call.result = WindowManager::kFrameX; break;    // SM_CXFIXEDFRAME
        case 8: call.result = WindowManager::kFrameY; break;    // SM_CYFIXEDFRAME
        case 9: call.result = 17; break;                        // SM_CYVTHUMB
        case 10: call.result = 17; break;                       // SM_CXHTHUMB
        case 11: call.result = 32; break;                       // SM_CXICON
        case 12: call.result = 32; break;                       // SM_CYICON
        case 13: call.result = 32; break;                       // SM_CXCURSOR
        case 14: call.result = 32; break;                       // SM_CYCURSOR
        case 15: call.result = WindowManager::kMenu; break;     // SM_CYMENU
        // ★ SM_SWAPBUTTON(23)：引擎真的问过（`.lst` 0x0040876B 附近 / boot 实测）。
        //   0 = 左右键没交换（真机默认值；headless 没有"用户设置"⇒ 用默认）。
        case 23: call.result = 0; break;
        case 28: call.result = 112; break;                      // SM_CXMIN
        case 29: call.result = 27; break;                       // SM_CYMIN
        default:
            shimLog("user32", "GetSystemMetrics", "nIndex=%d 未建模 ⇒ 0", idx);
            call.result = 0;
            break;
    }
}

void shimGetAsyncKeyState(X86& cpu, ShimCall& call) {
    // ★ 与 WM_KEYDOWN/UP 同源：SDL 事件源把键状态写进 WindowManager，这里只读同一份影子状态。
    //   Win32 返回 SHORT：最高位 = 当前按下；低字节 = 自上次查询后按过（本线暂不建模低字节）。
    // ★ `windows == nullptr` 的处置已统一到门（A 类 = LoudStop，⛔ 不再是"降级 0"）。
    if (hostThreadGate(cpu, HostGateClass::HostQueue, "GetAsyncKeyState") == HostGateDecision::LoudStop) {
        call.result = 0;
        return;
    }
    // ★ 采样计数（见 `host_window.h` 的 `inputSampleCount`）：这里是**唯一的电平读点** ——
    //   guest 从这一刻起真的"看见"了按下状态。⛔ 不改返回值。
    //   ⚠ 口径：`PeekMessageA` **不**计数（它在这条实现线里 219,164 次 / 400M 条 ⇒ 算进去等于没等；
    //   而且消息在队列里不会丢）。理由写在 `host_window.h`。
    // ★ 投递层（S1）：**读之前**先 flush（S2 的到期 step 会在这里落地；S1 只有一次判空）。
    input::deliverLevel(*cpu.windows, InputPoint::KeyLevel);
    cpu.windows->noteInputSample(cpu.clock ? cpu.clock->nowMs() : 0u);
    const std::uint32_t vk = call.u32(0) & 0xFFu;
    call.result = cpu.windows->keyDown(vk) ? 0x8000u : 0u;
}

void shimGetForegroundWindow(X86& cpu, ShimCall& call) {
    (void)cpu;
    // ★ 保持返回 0（SCOPE 候选"激活消息族不合成"）。引擎唯一站点是 `WM_TIMER(id=2)` 里
    //   `cmp eax, esi`：非 0 会每 10 s 合成一次 `WM_ACTIVATEAPP(TRUE)`，把光标居中 / 窗口重定位 /
    //   `set:CreateObject` 拉进未测量的引擎路径。⛔ 不要改成返回主窗口。
    //   引擎 `.data` 的 `0x551B3C = 1`（"启动即 active"）是本线**声明的不变量**，不靠本 API 维持。
    static bool noted = false;
    if (!noted) {
        noted = true;
        shimLog("user32", "GetForegroundWindow",
                "后台窗口不建模（恒 0）：不合成 WM_ACTIVATE / WM_ACTIVATEAPP / WM_SETFOCUS；"
                "引擎启动即认为 active（0x551B3C=1 是声明的不变量）");
    }
    call.result = 0;  // P0 没有“前台”概念；engine 只拿它做比较
}

void shimGetParent(X86& cpu, ShimCall& call) {
    (void)cpu;
    (void)call;
    call.result = 0;
}

void shimIsIconic(X86& cpu, ShimCall& call) {
    (void)cpu;
    (void)call;
    call.result = 0;
}

void shimSetRect(X86& cpu, ShimCall& call) {
    writeRect(cpu, call.u32(0), call.i32(1), call.i32(2), call.i32(3), call.i32(4));
    call.result = 1;
}

void shimSetRectEmpty(X86& cpu, ShimCall& call) {
    writeRect(cpu, call.u32(0), 0, 0, 0, 0);
    call.result = 1;
}

// ---- 消息队列 ----
void writeMsg(X86& cpu, std::uint32_t ea, const WinMessage& m) {
    if (!ea) return;
    cpu.mem->wr32(ea + 0, m.hwnd);
    cpu.mem->wr32(ea + 4, m.message);
    cpu.mem->wr32(ea + 8, m.wparam);
    cpu.mem->wr32(ea + 12, m.lparam);
    cpu.mem->wr32(ea + 16, m.time);
    cpu.mem->wr32(ea + 20, static_cast<std::uint32_t>(m.pt_x));
    cpu.mem->wr32(ea + 24, static_cast<std::uint32_t>(m.pt_y));
}

bool readMsg(X86& cpu, std::uint32_t ea, WinMessage* m) {
    if (!ea || !cpu.mem->committed(ea, 28)) return false;
    m->hwnd = cpu.mem->rd32(ea + 0);
    m->message = cpu.mem->rd32(ea + 4);
    m->wparam = cpu.mem->rd32(ea + 8);
    m->lparam = cpu.mem->rd32(ea + 12);
    m->time = cpu.mem->rd32(ea + 16);
    m->pt_x = static_cast<std::int32_t>(cpu.mem->rd32(ea + 20));
    m->pt_y = static_cast<std::int32_t>(cpu.mem->rd32(ea + 24));
    return true;
}

// =====================================================================================
// `PeekMessageA` 的过滤原语 —— **只挑"看哪一条"，不匹配的留在队列里**
//
// 文档（<https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-peekmessagea>）：
// "PeekMessage ... checks the thread message queue for a posted message ... and examines the
//  message (if any exist) that matches the window handle and the message filter range."
// ⇒ 过滤是**选择条件**：不匹配的消息不是"已经看过的"，⛔ 不许从队列里删除。
// ★ 本线旧实现在这里对每条不匹配的消息 `peek(&m, true)`（注释写着"留在队列里会死循环"）——
//   那是**静默丢消息**：一条消息被取走 = guest 永远看不到它。返回 0 是合法结果（调用方自己的循环
//   负责处理），死循环是实现缺陷、不是吞消息的许可。
// ★ 实现：`WindowManager::peekMatching` 从**队首**起找第一条匹配的（FIFO 不变）；
//   `PM_NOREMOVE` 只窥视，`PM_REMOVE` 只取走**命中那一条**。
// =====================================================================================
void shimPeekMessageA(X86& cpu, ShimCall& call) {
    if (hostThreadGate(cpu, HostGateClass::HostQueue, "PeekMessageA") == HostGateDecision::LoudStop) {
        call.result = 0;
        return;
    }
    const std::uint32_t msg_ea = call.u32(0);
    const std::uint32_t hwnd_filter = call.u32(1);
    const std::uint32_t min_filter = call.u32(2);
    const std::uint32_t max_filter = call.u32(3);
    const bool do_remove = (call.u32(4) & kPmRemove) != 0;
    // ★ 投递层（S1）：flush 在 `pumpTimers` **之前** ⇒ flush 出来的 `WM_*` 会被**本次** peek 看到。
    input::deliverQueue(*cpu.windows, InputPoint::PeekMsg);
    cpu.windows->pumpTimers(cpu);
    // 过滤条件（与文档一致）：hWnd != 0 ⇒ 只匹配该窗口（0 = 调用线程任意窗口）；
    // wMsgFilterMin / wMsgFilterMax != 0 ⇒ 只匹配 [min, max] 里的 message（0 = 该侧不限）。
    // ★ lift-opt #8（2026-11-22）：装进 `WindowManager::MessageFilter`（三个 `uint32` 的 POD）而不是
    //   每次构造一个 `std::function`。谓词语义**逐字搬过去**（见 `host_window.h` 的 `operator()`），
    //   `PM_REMOVE` 只摘命中那一条 / 不匹配的原地保留 / `WM_QUIT` 虚拟项 —— 全在 `peekMatching` 里，未动。
    const WindowManager::MessageFilter pred{hwnd_filter, min_filter, max_filter};
    WinMessage m;
    if (!cpu.windows->peekMatching(pred, &m, do_remove)) {
        // ★ **空队列 ⇒ 限频宿主泵**（设计 v2 §4.1 / `design-review.md` §2.2 B）：门（上面）→
        //   deliverQueue → pumpTimers → peekMatching → 空 ⇒ `pumpHostEventsPeek`（wait_ms=0）
        //   → stop 检查 → `!running` 返回 0 → **再 peek 一次**（泵期间新到的消息本次可见）。
        if (!cpu.windows->pumpHostEventsPeek(cpu)) {
            // 没装泵（headless / 纯夹具）或还在限频窗口内 ⇒ 行为与改动前逐字相同：返回 0。
            call.result = 0;
            return;
        }
        // ★ 关窗 / ESC 的**观察点之一**：泵之后、返回之前（设计 §4.1 第 3 条）。
        noteHostStopIfRequested(cpu);
        if (!cpu.running) {
            call.result = 0;
            return;
        }
        if (!cpu.windows->peekMatching(pred, &m, do_remove)) {
            // 泵之后仍然没有匹配 ⇒ 返回 0，**队列原样保留**（不匹配的消息仍然在那里，下次还能看到）。
            call.result = 0;
            return;
        }
    }
    writeMsg(cpu, msg_ea, m);
    call.result = 1;
}

void shimGetMessageA(X86& cpu, ShimCall& call) {
    if (hostThreadGate(cpu, HostGateClass::HostQueue, "GetMessageA") == HostGateDecision::LoudStop) {
        call.result = 0;
        return;
    }
    // ★ 投递层（S1）：空队列时由计划供给消息是 S5；S1 只有一次判空（行为逐字节不变）。
    input::deliverQueue(*cpu.windows, InputPoint::GetMsg);
    WinMessage m;
    if (!cpu.windows->get(cpu, &m)) {
        // ★ 关窗后 `get` 返回 false = **宿主停**（`noteHostStopIfRequested` 已在 `get` 里置停）。
        //   ⛔ 不能再走「headless 没有事件源」的 `shimAbort`（`register.h:142`，不可归因）。
        if (!cpu.running) {
            call.result = 0;
            return;
        }
        shimAbort("user32", "GetMessageA",
                  "没有消息可等：headless 没有宿主事件源（只有 --present window 才装 SDL 事件源）");
    }
    if (m.message == kWmQuit) {
        call.result = 0;
        return;
    }
    writeMsg(cpu, call.u32(0), m);
    call.result = 1;
}

// =====================================================================================
// `TranslateMessage` 的字符映射表（★ 只覆盖**明确有据**的键；⛔ 不臆造完整键盘布局）
//
// 文档：
//  · `TranslateMessage` —— 收到 `WM_KEYDOWN` 把它翻译成 `WM_CHAR`（`WM_SYSKEYDOWN` ⇒ `WM_SYSCHAR`）
//    投回线程消息队列。返回值：翻译出字符消息 ⇒ 非零；消息是 `WM_KEYDOWN` / `WM_KEYUP` /
//    `WM_SYSKEYDOWN` / `WM_SYSKEYUP` ⇒ **无论是否翻译**都非零；其它消息没被翻译 ⇒ 0。
//    <https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-translatemessage>
//  · `WM_CHAR`：`wParam` = 字符（UTF-16 码元；本线是 CP932/ASCII 的窗口消息语境，表里全是 <= 0xFF）；
//    `lParam` 的位：0-15 重复计数 · 16-23 扫描码 · 24 扩展键 · 29 上下文（ALT）· 30 前一键态 ·
//    31 转换态（WM_CHAR 恒 0）。TranslateMessage 投出的字符消息**沿用那条按键消息的位**。
//    <https://learn.microsoft.com/en-us/windows/win32/inputdev/wm-char>
//    <https://learn.microsoft.com/en-us/windows/win32/inputdev/wm-syschar>
//  · 虚拟键码（VK_*）与 US 标准键盘上的名字：
//    <https://learn.microsoft.com/en-us/windows/win32/inputdev/virtual-key-codes>
//  · Shift / CapsLock 的当前态：文档口径是"键盘状态"（`GetKeyState`），本线从**已有的影子按键表**
//    （`WindowManager::keyDown`，与 `GetAsyncKeyState` / WM_KEYDOWN 同一份）读，⛔ 不新开一份状态。
//    <https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-getkeystate>
//
// ★ 表的选择（有据才映射）：
//   · 字母 `VK_A`..`VK_Z`：大小写 = **Shift XOR CapsLock**（Windows 的 WM_CHAR 就是这个规则；
//     CapsLock 只影响字母，不影响数字 / 标点）。
//   · 数字 `'0'..'9'`：无 Shift ⇒ 数字本身；**Shift 按下 ⇒ 不投** —— US 布局 Shift+数字 是标点
//     （! @ # $ % ^ & * ( )），本线不臆造标点映射（那些字符属于布局数据，不在 VK 表里）。
//   · `VK_BACK` / `VK_TAB` / `VK_RETURN` / `VK_SPACE`：控制字符 / 空格（窗口消息语义固定）。
//   · `VK_OEM_*`：文档给的 **US 标准键盘**字符（VK 值布局无关，字符来自布局）。只收这一批
//     引擎输入框大概率会用的键；⛔ 不做 VK_OEM_102 / ABNT / 假名 / IME 键，也不做 Ctrl/Alt 组合
//     （`WM_CHAR` 里的控制字符另有来源；完整键盘布局状态机不在本线范围）。
//   ⇒ **本表没列出的键不投 `WM_CHAR`**（保持修前"没有字符消息"的行为）。理由：宁可少投一个字符，
//     也不要把猜出来的字符塞给 guest —— 猜错会静默走错输入路径，比缺失更难发现。
// =====================================================================================
bool charForVirtualKey(std::uint32_t vk, bool shift, bool caps, std::uint32_t* out) {
    auto set = [out](std::uint32_t ch) {
        if (out) *out = ch;
        return true;
    };
    if (vk >= 'A' && vk <= 'Z') return set((shift != caps) ? vk : (vk - 'A' + 'a'));
    if (vk >= '0' && vk <= '9') return shift ? false : set(vk);
    switch (vk) {
        case 0x08: return set('\b');      // VK_BACK
        case 0x09: return set('\t');      // VK_TAB
        case 0x0D: return set('\r');      // VK_RETURN
        case 0x20: return set(' ');       // VK_SPACE
        // VK_OEM_*（US 标准键盘；Shift 给上档字符）
        case 0xBA: return set(shift ? ':' : ';');   // VK_OEM_1      ;:
        case 0xBB: return set(shift ? '+' : '=');   // VK_OEM_PLUS   =+
        case 0xBC: return set(shift ? '<' : ',');   // VK_OEM_COMMA  ,<
        case 0xBD: return set(shift ? '_' : '-');   // VK_OEM_MINUS  -_
        case 0xBE: return set(shift ? '>' : '.');   // VK_OEM_PERIOD .>
        case 0xBF: return set(shift ? '?' : '/');   // VK_OEM_2      /?
        case 0xC0: return set(shift ? '~' : '`');   // VK_OEM_3      `~
        case 0xDB: return set(shift ? '{' : '[');   // VK_OEM_4      [{
        case 0xDC: return set(shift ? '|' : '\\');  // VK_OEM_5      \|
        case 0xDD: return set(shift ? '}' : ']');   // VK_OEM_6      ]}
        case 0xDE: return set(shift ? '"' : '\'');  // VK_OEM_7      '"
        default: return false;                       // 未覆盖 ⇒ 不投 WM_CHAR
    }
}

void shimTranslateMessage(X86& cpu, ShimCall& call) {
    // ★ `windows == nullptr` 的处置已统一到门（A 类 = LoudStop，⛔ 不再是"降级 0"）。
    if (hostThreadGate(cpu, HostGateClass::HostQueue, "TranslateMessage") == HostGateDecision::LoudStop) {
        call.result = 0;
        return;
    }
    // ★ 投递层（S1）：派生电平（shift / caps）读之前先 flush。
    input::deliverLevel(*cpu.windows, InputPoint::Translate);
    WinMessage m;
    if (!readMsg(cpu, call.u32(0), &m)) {
        // lpMsg 不可读 ⇒ 没有可翻译的消息（真机是未定义行为；本线按"没有"处理，⛔ 不假装翻译成功）
        call.result = 0;
        return;
    }
    // 文档：四种按键消息的返回值一律非零（无论是否投出了字符消息）；其它消息 ⇒ 0。
    const bool is_key_down = (m.message == kWmKeyDown || m.message == kWmSysKeyDown);
    const bool is_key_msg = is_key_down || m.message == kWmKeyUp || m.message == kWmSysKeyUp;
    if (!is_key_msg) {
        call.result = 0;
        return;
    }
    if (is_key_down) {
        // ★ 修饰键状态从**已有的按键状态表**读（见 `charForVirtualKey` 的文档引用）。
        //   `VK_SHIFT` 之外也读左右 Shift 的 VK：`GetKeyState(VK_SHIFT)` 的语义是把左右合并；
        //   本线的 SDL 映射只写 0x10，但脚本注入可以按 0xA0/0xA1 写。
        const bool shift = cpu.windows->keyDown(0x10u) || cpu.windows->keyDown(0xA0u) ||
                           cpu.windows->keyDown(0xA1u);   // VK_SHIFT / VK_LSHIFT / VK_RSHIFT
        const bool caps = cpu.windows->keyDown(0x14u);    // VK_CAPITAL
        std::uint32_t ch = 0;
        if (charForVirtualKey(m.wparam & 0xFFu, shift, caps, &ch)) {
            WinMessage cm;
            cm.hwnd = m.hwnd;
            cm.message = (m.message == kWmSysKeyDown) ? kWmSysChar : kWmChar;
            cm.wparam = ch;
            // 文档：WM_CHAR 的位（重复计数 / 扫描码 / 扩展键 / 上下文 / 前一键态）沿用那条按键消息；
            // bit31（转换态）WM_CHAR 恒 0，而 WM_KEYDOWN 的 bit31 本来就是 0 ⇒ 整份复制即可。
            cm.lparam = m.lparam;
            cm.time = cpu.clock ? cpu.clock->nowMs() : m.time;
            cm.pt_x = m.pt_x;
            cm.pt_y = m.pt_y;
            cpu.windows->post(cm);
            shimLog("user32", "TranslateMessage", "msg=0x%04X vk=0x%02X ⇒ 投 %s wParam=0x%02X（shift=%d caps=%d）",
                    m.message, m.wparam & 0xFFu, cm.message == kWmSysChar ? "WM_SYSCHAR" : "WM_CHAR", ch,
                    shift ? 1 : 0, caps ? 1 : 0);
        }
    }
    call.result = 1;  // 按键消息：文档规定无论翻译与否都返回非零
}

void shimDispatchMessageA(X86& cpu, ShimCall& call) {
    if (hostThreadGate(cpu, HostGateClass::HostQueue, "DispatchMessageA") == HostGateDecision::LoudStop) {
        call.result = 0;
        return;
    }
    const std::uint32_t msg_ea = call.u32(0);
    WinMessage m;
    if (!readMsg(cpu, msg_ea, &m)) {
        call.result = 0;
        return;
    }
    // ★ 投递层（S1）：队列消费端 —— flush 在 `readMsg` 之后、派发之前，保证"投递的消息"与
    //   "派发"的顺序一致（S1 只有一次判空）。
    // ★ **Dispatch 不泵宿主事件**（设计 v2 §4.1）：它不读队列，只是把已取出的消息交给 WndProc；
    //   在这里加泵会让"派发"多一条与消息无关的宿主副作用（负向守卫 `dispatch-no-pump` 钉住）。
    input::deliverQueue(*cpu.windows, InputPoint::Dispatch);
    HostWindow* w = cpu.windows->find(m.hwnd);
    // ★ 诊断（info 档；⛔ 默认 warn 不打印）：这条是"guest 真的把消息交给了 WndProc"的唯一证据。
    //   与 `[present] post WM_CLOSE …` 配对判读：只投递、不派发 ⇒ guest 的确认框没机会建
    //   （判读表见 .tmp/close-path/wm-close.md §5.4）。
    lift::logAt(lift::LogLevel::Info, lift::LogShim, "[msg] ", "dispatch msg=0x%04X hwnd=%08X",
                m.message, m.hwnd);
    if (!w || w->proc == 0) {
        call.result = defWindowProcHost(m.hwnd, m.message, m.wparam, m.lparam);
        return;
    }
    // ★ AOT v13 / S4a：`DispatchMessageA` 走同步调用（S4b 把其余 WndProc 生产者一并迁入）。
    //   同步调用可用 ⇒ WndProc 已经在宿主 C++ 栈里跑完，`call` / `cpu` 就是最终现场；
    //   OFF / 结构不可用仍走下面的旧 `startWndProc` 兜底。
    if (dispatchWndProcSync(cpu, m.hwnd, m.message, m.wparam, m.lparam, call)) return;
    std::string err;
    const bool started = startWndProc(
        cpu, m.hwnd, m.message, m.wparam, m.lparam, 4u + call.stdcall_bytes, "DispatchMessageA/WndProc",
        [](X86&, std::uint32_t r, std::uint32_t* out) {
            *out = r;
            return true;
        },
        &err);
    if (!started) shimAbort("user32", "DispatchMessageA", "启动 WndProc 失败：%s", err.c_str());
    finishShim(call, true);
}

void shimPostMessageA(X86& cpu, ShimCall& call) {
    if (hostThreadGate(cpu, HostGateClass::HostQueue, "PostMessageA") == HostGateDecision::LoudStop) {
        call.result = 0;
        return;
    }
    WinMessage m;
    m.hwnd = call.u32(0);
    m.message = call.u32(1);
    m.wparam = call.u32(2);
    m.lparam = call.u32(3);
    m.time = cpu.clock ? cpu.clock->nowMs() : 0;
    if (!cpu.windows->find(m.hwnd) && m.hwnd != 0) {
        shimLog("user32", "PostMessageA", "hwnd=%08X 不存在 ⇒ 仍入队（P0 不校验跨线程/窗口）", m.hwnd);
    }
    cpu.windows->post(m);
    call.result = 1;
}

void shimSendMessageA(X86& cpu, ShimCall& call) {
    if (hostThreadGate(cpu, HostGateClass::HostQueue, "SendMessageA") == HostGateDecision::LoudStop) {
        call.result = 0;
        return;
    }
    const std::uint32_t hwnd = call.u32(0);
    const std::uint32_t msg = call.u32(1);
    const std::uint32_t wp = call.u32(2);
    const std::uint32_t lp = call.u32(3);
    HostWindow* w = cpu.windows->find(hwnd);
    if (!w || w->proc == 0) {
        call.result = defWindowProcHost(hwnd, msg, wp, lp);
        return;
    }
    // ★ S4b：同步可用 ⇒ 回调已跑完，Normal 结果 = 回调 EAX；OFF / 结构不可用走旧路。
    if (wndProcSyncCall(cpu, hwnd, msg, wp, lp, "SendMessageA/WndProc", call,
                        [](X86&, ShimCall& cl, const proto::GuestSyncResult& r) { cl.result = r.eax; })) {
        return;
    }
    std::string err;
    const bool started = startWndProc(
        cpu, hwnd, msg, wp, lp, 4u + call.stdcall_bytes, "SendMessageA/WndProc",
        [](X86&, std::uint32_t r, std::uint32_t* out) {
            *out = r;
            return true;
        },
        &err);
    if (!started) shimAbort("user32", "SendMessageA", "启动 WndProc 失败：%s", err.c_str());
    finishShim(call, true);
}

void shimPostQuitMessage(X86& cpu, ShimCall& call) {
    if (hostThreadGate(cpu, HostGateClass::HostQueue, "PostQuitMessage") == HostGateDecision::LoudStop) {
        call.result = 0;
        return;
    }
    const std::uint32_t code = call.u32(0);
    cpu.windows->postQuit(code);
    shimLog("user32", "PostQuitMessage", "exit_code=%u", code);
    call.result = 0;
}

void shimWaitMessage(X86& cpu, ShimCall& call) {
    if (hostThreadGate(cpu, HostGateClass::HostQueue, "WaitMessage") == HostGateDecision::LoudStop) {
        call.result = 1;
        return;
    }
    // ★ 投递层（S1）：队列读点，flush 在 `pumpTimers` 之前。
    input::deliverQueue(*cpu.windows, InputPoint::WaitMessage);
    cpu.windows->pumpTimers(cpu);
    // ★ 空队列的**限频非阻塞**宿主泵（设计 v2 §4.1；Wait 也读消息队列，职责与 Peek 同形）。
    if (cpu.windows->pumpHostEventsPeek(cpu)) noteHostStopIfRequested(cpu);
    // ⛔ 不推时钟（那需要虚拟时钟）：墙钟只由真实时间/`Sleep` 推进；本 shim 不阻塞宿主。
    // ★ 偏差记录：WaitMessage 不阻塞；真正的等待发生在随后的 `GetMessageA`（宿主消息泵）。
    static bool noted = false;
    if (!noted) {
        noted = true;
        shimLog("user32", "WaitMessage",
                "不阻塞（只 pumpTimers + 限频宿主泵）；真等待在随后的 GetMessageA 宿主泵");
    }
    call.result = 1;
}

void shimIsDialogMessageA(X86& cpu, ShimCall& call) {
    (void)cpu;
    (void)call;
    call.result = 0;  // 本作没有 Win32 对话框（AGERC 是 stub）
}

void shimGetQueueStatus(X86& cpu, ShimCall& call) {
    if (hostThreadGate(cpu, HostGateClass::HostQueue, "GetQueueStatus") == HostGateDecision::LoudStop) {
        call.result = 0;
        return;
    }
    (void)call.u32(0);
    // ★ 投递层（S1）：这是**队列读点**（见 `runtime/input.h` 的四类）。今天返回值恒 0（P0
    //   保守"没有队列状态"）；下面那次 `queueSize()` 读**不改变返回值**，只让"本函数读消息队列"
    //   在源码上成立（守卫 ② 按谓词判，不按名单 —— 否则它会被判成"没接线的队列读者"）。
    // ★ 偏差记录（SCOPE 候选"线程消息队列不建模"）：本线没有线程消息队列，恒 0 只门控 guest 的
    //   `AMUnblock` 排空 + 重投分支（`0x4CFA52 jz`）；`MsgWaitForMultipleObjects` 的返回值来自
    //   自己的 `edi`（`0x4CFA9C mov eax, edi`），**不受 QS 位影响**。⛔ 不实现真队列。
    static bool noted = false;
    if (!noted) {
        noted = true;
        shimLog("user32", "GetQueueStatus",
                "线程消息队列不建模（恒 0）：返回 0 只门控 guest 的 drain/repost 分支，"
                "不影响 MsgWaitForMultipleObjects 返回值");
    }
    if (cpu.windows != nullptr) {
        input::deliverQueue(*cpu.windows, InputPoint::QueueStatus);
        const std::size_t pending = cpu.windows->queueSize();
        (void)pending;
    }
    call.result = 0;  // P0：保守返回“没有队列状态”；引擎只在少数路径读
}

void shimSetTimer(X86& cpu, ShimCall& call) {
    if (hostThreadGate(cpu, HostGateClass::HostQueue, "SetTimer") == HostGateDecision::LoudStop) {
        call.result = 0;
        return;
    }
    const std::uint32_t id = cpu.windows->setTimer(cpu, call.u32(0), call.u32(1), call.u32(2));
    shimLog("user32", "SetTimer", "hwnd=%08X id=%u elapse=%u ⇒ id=%u", call.u32(0), call.u32(1), call.u32(2), id);
    call.result = id;
}

void shimKillTimer(X86& cpu, ShimCall& call) {
    if (hostThreadGate(cpu, HostGateClass::HostQueue, "KillTimer") == HostGateDecision::LoudStop) {
        call.result = 0;
        return;
    }
    const bool ok = cpu.windows->killTimer(call.u32(0), call.u32(1));
    call.result = ok ? 1 : 0;
}

void shimPostThreadMessageA(X86& cpu, ShimCall& call) {
    (void)cpu;
    shimLog("user32", "PostThreadMessageA", "线程消息未建模（P0 单线程）⇒ TRUE");
    call.result = 1;
}

void shimRegisterWindowMessageA(X86& cpu, ShimCall& call) {
    (void)cpu;
    const std::string name = call.str(0);
    // 确定性：0xC000 + 简单 FNV-1a 低 12 位（只用于本进程内的注册消息）
    std::uint32_t h = 2166136261u;
    for (unsigned char c : name) {
        h ^= c;
        h *= 16777619u;
    }
    call.result = 0xC000u + (h & 0x0FFFu);
    // ★ 每次调用都记（不首调用）：12 位哈希碰撞只有"名字 → id"并排时才能发现 ⇒ 逐条 Debug。
    //   ⛔ 不改返回值（确定性优先；真机返回值是系统分配的 atom）。
    shimLogDebug("user32", "RegisterWindowMessageA", "\"%s\" ⇒ 0x%04X（0xC000 + FNV-1a 低 12 位）",
                 name.c_str(), call.result);
}

// =====================================================================================
// 动态导出补登记（2026-12-03 · REQ-01M8X2NMZSH4WXAVBFPWRNCPME）
//
// 引擎在**异常 / 致命错误报告**路径上动态解析这 5 个 user32 名字
// （`.lst` 0x50811D–0x508175；依据 `docs/03-emulator/residual-api/imports.md` §4）。
// 它们在 shim 注册表里没有条目时，`GetProcAddress` 返回 `0 + ERROR_PROC_NOT_FOUND(127)`
// —— 真机上却会成功，所以那是**静默回落**，不是 loud trap。本段把每个名字落成显式实现：
//   · 能给出 headless 真值的就给（活动窗口 / popup = 主窗口；没有窗口 = 0）；
//   · 本线没有的能力就**明确失败**（window station / user object = 0 + ERROR_INVALID_HANDLE(6)），
//     ⛔ 不造一个"假句柄 + 假名字/假长度"让引擎以为查询成功。
//
// ★ MessageBoxW 的模态语义照 `user32_menu.cpp` 的 `MessageBoxA`（该文件不许动）：
//   同一个 `hostThreadGate(HostGateClass::Modal)`、同一套 `runtime/message_box.h` 纯映射、
//   同一个 `PresentSink::showSystemMessageBox`，headless / feeder / 无 sink 一律返回默认键值。
//   ⛔ 不开第二条窗口路径。唯一差别是文本入参：W 版是 **UTF-16**（A 版是 CP932 字节），
//   所以直接 `utf16ToUtf8`；A 版的 `escapeLogText` 是文件内静态函数 ⇒ 这里按同样的显示规则
//   留一份最小实现（只是日志换行转义，不参与语义）。
// =====================================================================================
constexpr std::uint32_t kErrInvalidHandle = 6u;  // ERROR_INVALID_HANDLE

struct WideRead {
    std::u16string text;
    bool truncated = false;
    bool uncommitted = false;
};

// guest 的 W 版入参：逐码元查 `committed`（⛔ 不直接 `rd16` 4096 次），上限 4096 个 UTF-16 码元
// （与 `ShimCall::wstr` 同界）。未提交 / 未终止都显式记下，调用方负责打日志。
WideRead readWideBounded(X86& cpu, std::uint32_t ea, std::size_t max_units) {
    WideRead out;
    if (ea == 0) return out;
    for (std::size_t i = 0; i < max_units; ++i) {
        const std::uint32_t at = ea + static_cast<std::uint32_t>(i * 2u);
        if (!cpu.mem->committed(at, 2)) {
            out.uncommitted = true;
            return out;
        }
        const char16_t c = static_cast<char16_t>(cpu.mem->rd16(at));
        if (c == 0) return out;
        out.text.push_back(c);
    }
    out.truncated = true;
    return out;
}

// 日志里的文本必须留在一行内（与 MessageBoxA 的 `escapeLogText` 同一条规则：\r / \n / \t / \xNN）。
std::string escapeOneLine(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (const char ch : s) {
        const unsigned char c = static_cast<unsigned char>(ch);
        switch (c) {
            case '\r': out += "\\r"; break;
            case '\n': out += "\\n"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20 || c == 0x7F) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\x%02X", static_cast<unsigned>(c));
                    out += buf;
                } else {
                    out.push_back(ch);
                }
        }
    }
    return out;
}

void shimMessageBoxW(X86& cpu, ShimCall& call) {
    // ★ 门在入口（与 MessageBoxA 同一类、同一判据）：LoudStop 先于任何宿主对象访问。
    const HostGateDecision gate = hostThreadGate(cpu, HostGateClass::Modal, "MessageBoxW");
    if (gate == HostGateDecision::LoudStop) {
        call.result = 0;
        return;
    }
    // 参数：hWnd / lpText / lpCaption / uType（⛔ 不查 hWnd：headless 的 MessageBox 不要求窗口有效）
    const std::uint32_t hwnd = call.u32(0);
    const std::uint32_t text_ea = call.u32(1);
    const std::uint32_t cap_ea = call.u32(2);
    const std::uint32_t type = call.u32(3);
    // ★ 在第一次 Yield 之前把两段 guest 文本读成宿主字符串（设计 §1.2：跨 Yield 的 call.wstr 作废）。
    const WideRead text_w = readWideBounded(cpu, text_ea, 4096);
    const WideRead cap_w = readWideBounded(cpu, cap_ea, 4096);
    std::size_t bad_text = 0;
    std::size_t bad_cap = 0;
    const std::string text_utf8 = utf16ToUtf8(text_w.text, &bad_text);
    const std::string caption_utf8 = utf16ToUtf8(cap_w.text, &bad_cap);
    const std::string text = escapeOneLine(text_utf8);
    const std::string caption = escapeOneLine(caption_utf8);
    const ModalSpec spec = makeMessageBoxSpec(type, caption_utf8, text_utf8);
    const std::uint32_t fallback = modalDefaultResult(spec);
    shimLogWarn("user32", "MessageBoxW",
                "type=0x%08X caption=\"%s\" text=\"%s\" ⇒ 默认键值 %u（窗口档进宿主模态；headless "
                "立即返回）",
                type, caption.c_str(), text.c_str(), fallback);
    if (spec.unknown_type) {
        shimLogWarn("user32", "MessageBoxW",
                    "未知的 uType 低 4 位（0x%08X & 0x0F = 0x%X）⇒ 按 MB_OK 处理（⛔ 不静默）", type,
                    type & 0x0Fu);
    }
    if (spec.defbutton_overridden) {
        shimLogDebug("user32", "MessageBoxW",
                     "MB_YESNO 收到显式 DEFBUTTONn（0x%08X）⇒ 忽略、默认键强制 IDNO(7)", type);
    }
    if (bad_text != 0 || bad_cap != 0) {
        shimLogWarn("user32", "MessageBoxW",
                    "⚠ 文本里有 %u 个未配对代理（caption %u / text %u）⇒ 已写 '?'（⛔ 不静默）",
                    static_cast<unsigned>(bad_text + bad_cap), static_cast<unsigned>(bad_cap),
                    static_cast<unsigned>(bad_text));
    }
    if (text_w.uncommitted || cap_w.uncommitted || text_w.truncated || cap_w.truncated) {
        shimLogWarn("user32", "MessageBoxW",
                    "文本在 %s%s%s%s 处停止读取（text@0x%08X caption@0x%08X hwnd=0x%08X；"
                    "上限 4096 码元）",
                    text_w.uncommitted ? "text 未提交页 " : "", text_w.truncated ? "text 超限 " : "",
                    cap_w.uncommitted ? "caption 未提交页 " : "", cap_w.truncated ? "caption 超限 " : "",
                    text_ea, cap_ea, hwnd);
    }

    // ★ 分支口径与 MessageBoxA 逐条同形：只有"主线程 + 有窗口 sink"才弹系统对话框。
    HostServices* host = hostOf(cpu);
    std::uint32_t result = fallback;
    PresentSink* sink = nullptr;
    if (host != nullptr) {
        if (gate == HostGateDecision::Degrade) {
            shimLogWarn("user32", "MessageBoxW",
                        "在音频 feeder 线程上被调用 ⇒ headless 语义：立即返回默认值 %u（⛔ 不碰窗口）",
                        fallback);
        } else if (!host->presenter().hasSink()) {
            shimLogWarn("user32", "MessageBoxW",
                        "headless / 没有窗口 sink ⇒ 立即返回默认值 %u（⛔ 不弹系统框、不阻塞）", fallback);
        } else {
            sink = host->presenter().sink();
        }
    } else {
        shimLogWarn("user32", "MessageBoxW",
                    "没有宿主服务（纯夹具 / AOT 未装配）⇒ 立即返回默认值 %u（⛔ 不阻塞）", fallback);
    }
    if (sink != nullptr) {
        std::uint32_t shown = fallback;
        if (sink->showSystemMessageBox(spec, &shown)) {
            result = shown;
        } else {
            shimLogWarn("user32", "MessageBoxW",
                        "系统对话框起不来（SDL_ShowMessageBox 失败）⇒ 用默认值 %u（⛔ 不挂死）", fallback);
        }
    }
    noteMessageBoxCall(type, result);
    call.result = result;
}

// ★ GetActiveWindow / GetLastActivePopup：本线只建模**主窗口**（本作单窗口），没有独立的
//   "活动窗口 / popup" 状态 ⇒ 两者同口径：有主窗口返回主窗口 HWND，没有返回 0。
//   ⛔ 不返回一个编造的活动窗口句柄。
void shimGetActiveWindow(X86& cpu, ShimCall& call) {
    if (hostThreadGate(cpu, HostGateClass::HostQueue, "GetActiveWindow") ==
        HostGateDecision::LoudStop) {
        call.result = 0;
        return;
    }
    const std::uint32_t main = cpu.windows ? cpu.windows->primaryWindow() : 0;
    shimLog("user32", "GetActiveWindow",
            "主窗口 0x%08X ⇒ 返回 0x%08X（本线没有独立的活动窗口状态：有主窗口即返回它，否则 0）",
            main, main);
    call.result = main;
}

void shimGetLastActivePopup(X86& cpu, ShimCall& call) {
    if (hostThreadGate(cpu, HostGateClass::HostQueue, "GetLastActivePopup") ==
        HostGateDecision::LoudStop) {
        call.result = 0;
        return;
    }
    const std::uint32_t owner = call.u32(0);
    const std::uint32_t main = cpu.windows ? cpu.windows->primaryWindow() : 0;
    shimLog("user32", "GetLastActivePopup",
            "hwnd=0x%08X：本线没有 popup ⇒ 返回主窗口 0x%08X（没有主窗口时 0）", owner, main);
    call.result = main;
}

// ★ 本线 headless ⇒ **没有真正的 window station**。⛔ 不返回假句柄：一旦返回，
//   `GetUserObjectInformationW` 就得为它编造名字 / 类型 / 长度，那才是"假成功"。
//   真机失败值的形态是 0 + ERROR_INVALID_HANDLE(6)（调用方按无效句柄走失败分支）。
void shimGetProcessWindowStation(X86& cpu, ShimCall& call) {
    (void)call;
    cpu.shim.last_error = kErrInvalidHandle;
    shimLogWarn("user32", "GetProcessWindowStation",
                "headless 没有真正的 window station ⇒ 返回 0 + ERROR_INVALID_HANDLE(6)"
                "（⛔ 不发假句柄）");
    call.result = 0;
}

// ★ 没有 window station / user object 可查 ⇒ 对 0 与任何"假句柄"都返回 0 + 错误 6。
//   ⛔ 不写 pvInfo / lpnLengthNeeded：本线没有可报的名字 / 类型 / 长度，写任何值都是假数据。
void shimGetUserObjectInformationW(X86& cpu, ShimCall& call) {
    const std::uint32_t obj = call.u32(0);
    const std::uint32_t index = call.u32(1);
    const std::uint32_t buf = call.u32(2);
    const std::uint32_t len = call.u32(3);
    const std::uint32_t needed = call.u32(4);
    (void)buf;
    (void)len;
    (void)needed;
    cpu.shim.last_error = kErrInvalidHandle;
    shimLog("user32", "GetUserObjectInformationW",
            "句柄 0x%08X（nIndex=%u）：headless 没有 window station / user object ⇒ 返回 0 + "
            "ERROR_INVALID_HANDLE(6)；⛔ 不写 pvInfo / lpnLengthNeeded",
            obj, index);
    call.result = 0;
}

}  // namespace

void registerUser32WindowShims(ShimRegistry& s) {
    s.add("user32", "RegisterClassExA", Conv::Stdcall, 1, &shimRegisterClassExA);
    s.add("user32", "CreateWindowExA", Conv::Stdcall, 12, &shimCreateWindowExA);
    s.add("user32", "DestroyWindow", Conv::Stdcall, 1, &shimDestroyWindow);
    s.add("user32", "ShowWindow", Conv::Stdcall, 2, &shimShowWindow);
    s.add("user32", "UpdateWindow", Conv::Stdcall, 1, &shimUpdateWindow);
    s.add("user32", "DefWindowProcA", Conv::Stdcall, 4, &shimDefWindowProcA);
    s.add("user32", "GetClientRect", Conv::Stdcall, 2, &shimGetClientRect);
    s.add("user32", "GetWindowRect", Conv::Stdcall, 2, &shimGetWindowRect);
    s.add("user32", "ClientToScreen", Conv::Stdcall, 2, &shimClientToScreen);
    s.add("user32", "ScreenToClient", Conv::Stdcall, 2, &shimScreenToClient);
    s.add("user32", "SetWindowPos", Conv::Stdcall, 7, &shimSetWindowPos);
    s.add("user32", "GetWindowLongA", Conv::Stdcall, 2, &shimGetWindowLongA);
    s.add("user32", "SetWindowLongA", Conv::Stdcall, 3, &shimSetWindowLongA);
    s.add("user32", "GetWindowPlacement", Conv::Stdcall, 2, &shimGetWindowPlacement);
    s.add("user32", "InvalidateRect", Conv::Stdcall, 3, &shimInvalidateRect);
    s.add("user32", "ValidateRect", Conv::Stdcall, 2, &shimValidateRect);
    s.add("user32", "GetUpdateRgn", Conv::Stdcall, 3, &shimGetUpdateRgn);
    s.add("user32", "ValidateRgn", Conv::Stdcall, 2, &shimValidateRgn);
    s.add("user32", "GetSystemMetrics", Conv::Stdcall, 1, &shimGetSystemMetrics);
    s.add("user32", "GetAsyncKeyState", Conv::Stdcall, 1, &shimGetAsyncKeyState);
    s.add("user32", "GetForegroundWindow", Conv::Stdcall, 0, &shimGetForegroundWindow);
    s.add("user32", "GetParent", Conv::Stdcall, 1, &shimGetParent);
    s.add("user32", "IsIconic", Conv::Stdcall, 1, &shimIsIconic);
    s.add("user32", "SetRect", Conv::Stdcall, 5, &shimSetRect);
    s.add("user32", "SetRectEmpty", Conv::Stdcall, 1, &shimSetRectEmpty);

    s.add("user32", "PeekMessageA", Conv::Stdcall, 5, &shimPeekMessageA);
    s.add("user32", "GetMessageA", Conv::Stdcall, 4, &shimGetMessageA);
    s.add("user32", "TranslateMessage", Conv::Stdcall, 1, &shimTranslateMessage);
    s.add("user32", "DispatchMessageA", Conv::Stdcall, 1, &shimDispatchMessageA);
    s.add("user32", "PostMessageA", Conv::Stdcall, 4, &shimPostMessageA);
    s.add("user32", "SendMessageA", Conv::Stdcall, 4, &shimSendMessageA);
    s.add("user32", "PostQuitMessage", Conv::Stdcall, 1, &shimPostQuitMessage);
    s.add("user32", "WaitMessage", Conv::Stdcall, 0, &shimWaitMessage);
    s.add("user32", "IsDialogMessageA", Conv::Stdcall, 2, &shimIsDialogMessageA);
    s.add("user32", "GetQueueStatus", Conv::Stdcall, 1, &shimGetQueueStatus);
    s.add("user32", "SetTimer", Conv::Stdcall, 4, &shimSetTimer);
    s.add("user32", "KillTimer", Conv::Stdcall, 2, &shimKillTimer);
    s.add("user32", "PostThreadMessageA", Conv::Stdcall, 4, &shimPostThreadMessageA);
    s.add("user32", "RegisterWindowMessageA", Conv::Stdcall, 1, &shimRegisterWindowMessageA);

    // ★ 动态导出补登记（`docs/03-emulator/residual-api/imports.md` §4 的 5 个 user32 名字）：
    //   引擎在 `.lst` 0x50811D–0x508175 动态解析。追加在**表尾** ⇒ 已有条目的 `ShimDef::id`
    //   （= trace 顺序）一个不动。
    s.add("user32", "MessageBoxW", Conv::Stdcall, 4, &shimMessageBoxW);
    s.add("user32", "GetActiveWindow", Conv::Stdcall, 0, &shimGetActiveWindow);
    s.add("user32", "GetLastActivePopup", Conv::Stdcall, 1, &shimGetLastActivePopup);
    s.add("user32", "GetProcessWindowStation", Conv::Stdcall, 0, &shimGetProcessWindowStation);
    s.add("user32", "GetUserObjectInformationW", Conv::Stdcall, 5, &shimGetUserObjectInformationW);
}

}  // namespace lift
