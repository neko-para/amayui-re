// emulator-lift · 消息泵 / 宿主 stop 的 pure 守卫（设计 v2 §4 / 拆单 #4）
//
// 判据（红了意味着什么）：
//   ① `message-pump-stop/stop-after-pump`：`PeekMessageA` 的空队列限频泵观察到关窗之后，
//      **本次 Peek 的宿主泵**必须把机停掉（`Stopped` + `stop_why` 逐字 `present: 窗口关闭`
//      + `!running`），而不是"泵完了但没人看 stop"（改前跑 `UntilEa`）。
//   ② `message-pump-stop/peek-nonblocking`：Peek 的宿主泵拿到 `wait_ms == 0`
//      （Peek 是非阻塞语义；**只断 0**，⛔ 不断 4 ms 阈值 / 不断次数）。
//   ③ `message-pump-stop/get-stop`：`GetMessageA` 走 `WindowManager::get` 的**阻塞泵**
//      （`wait_ms == 5`），关窗后 `get` 返回 false、`shimGetMessageA` **不 abort**（`Stopped`）。
//   ④ `message-pump-stop/dispatch-no-pump`：`DispatchMessageA` **不泵**宿主事件（负向守卫）。
//   ⑤ `message-pump-stop/host-stop-reason`：观察点写 `X86::host_stop_reason`
//      （只装 `controlStopReason()`；普通关窗靠 `stop_why` 的指针识别）。
//   ⑥ `message-pump/guest-destroy-stops`（★ SC2060）：**停机只能来自 guest 的关窗链** ——
//      guest `DestroyWindowA` → shim 同步发 `WM_DESTROY` → guest WndProc 里 `PostQuitMessageA(0)`
//      → `GetMessageA` 拿到 `WM_QUIT` 返回 0（**不 abort**）→ guest 自己 `ExitProcess(0)` ⇒ `Stopped`。
//      判据：全程宿主 `stopRequested()` 为假、`stop_why` / `host_stop_reason` 都不被写（⛔ 宿主
//      不许替 guest 决定停机）。红 ⇒ 又出现了"用户点 X ⇒ 无提示直接退出"的宿主抢跑。
//
// ★ 夹具的**关键设计**（`design-review.md` §1.3）：`Machine::run` 的**块边界泵保留**（它是退役
//   解释器夹具，`present-window` P3 依赖它），而那个泵也会读 `presenter_.stopRequested()`。
//   如果假 sink 的 `pumpHostEvents()` 什么都不做，边界泵仍可能替测试把机停掉 ⇒ 断言会**假绿**。
//   ⇒ 假 sink 的 `pumpHostEvents()` **清掉 stop**（并计 `boundary_pumps`），于是"唯一允许的观察点"
//   之外的观察点**结构上不可能**满足 stop 断言。另加两道保险：guest 程序 < 4096 条（边界的第二次
//   泵要 `insns + 4096`）与 `boundary_pumps >= 1` 的机械断言。
// ★ 本用例**不用** `Fixture::call`：它要求 `UntilEa`，而新 stop 检查会让 run 以 `Stopped` 收口。
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "check.h"
#include "fixture.h"
#include "win32-obj/host_stop.h"
#include "win32-obj/host_window.h"
#include "interp/machine.h"
#include "host/present.h"
#include "win32-shim/register.h"

namespace {

constexpr std::uint32_t kMsgBase = 0x00420000u;
constexpr std::uint32_t kSentinel = 0xFFFFFFFFu;

// 假 sink：`pumpHostEvents()` **清掉** stop —— 边界泵的下一句 `stopRequested()` 恒 false，
// 于是 stop 只可能由"消息读点之后的 `noteHostStopIfRequested`"观察到。
// ⛔ 这不是"模拟真实 sink"，是测试替身故意让边界观察点失效（见文件头）。
struct FakeSink final : lift::PresentSink {
    bool stop = false;
    bool control = false;
    int boundary_pumps = 0;
    bool submitFrame(const lift::SurfaceArena&, const lift::GuestSurface&, std::string*) override {
        return true;
    }
    void pumpHostEvents() override {
        ++boundary_pumps;
        stop = false;
    }
    bool stopRequested() const override { return stop; }
    const char* controlStopReason() const override { return control ? "window-closed" : nullptr; }
};

struct Harness {
    lift_fixture::Fixture f;
    FakeSink* sink = nullptr;
    std::uint32_t peek_stub = 0;
    std::uint32_t get_stub = 0;
    std::uint32_t dispatch_stub = 0;
    std::uint32_t msg_ea = 0;
    std::vector<std::uint32_t> waits;
    int pumps = 0;
    bool running_when_pumped = true;
    bool stop_on_pump = false;

    bool setup() {
        if (!f.ok) return false;
        lift::registerUser32WindowShims(f.m.shims());
        peek_stub = f.use("user32", "PeekMessageA");
        get_stub = f.use("user32", "GetMessageA");
        dispatch_stub = f.use("user32", "DispatchMessageA");
        msg_ea = f.zeroData(28);
        if (peek_stub == 0 || get_stub == 0 || dispatch_stub == 0 || msg_ea == 0) return false;
        auto* s = new FakeSink();
        sink = s;
        f.m.presenter().setSink(std::unique_ptr<lift::PresentSink>(s));
        lift::WindowManager* wm = f.m.cpu().windows;
        wm->setHostEventPump([this](lift::X86& c, std::uint32_t ms) {
            waits.push_back(ms);
            ++pumps;
            running_when_pumped = c.running;
            if (stop_on_pump) sink->stop = true;  // 泵「观察到」关窗（只有消息读点能走到这里）
        });
        return true;
    }

    // 铺一段 `push 参数…; call 桩; ret` 并跑（until = 哨兵，max_insns 短 ⇒ 块边界只泵一次）。
    lift::RunResult callShim(std::uint32_t stub, std::initializer_list<std::uint32_t> args) {
        lift_fixture::Asm a(lift_fixture::kCodeBase);
        // stdcall：参数**逆序**压栈（最后一个参数先压）。
        const std::vector<std::uint32_t> v(args);
        for (auto it = v.rbegin(); it != v.rend(); ++it) a.pushImm(*it);
        a.callRel(stub);
        a.ret();
        std::string err;
        if (!f.m.placeCode(lift_fixture::kCodeBase, a.b.data(), a.b.size(), &err)) {
            LIFT_CHECK(false);
            return {};
        }
        f.rearmStack();
        f.m.cpu().eip = lift_fixture::kCodeBase;
        lift::RunOptions opt;
        opt.until_ea = kSentinel;
        opt.max_insns = 64;
        return f.m.run(opt);
    }
};

void stopTriple(const Harness& h, const char* who) {
    LIFT_CHECK(!h.f.m.cpu().running);
    LIFT_CHECK(h.f.m.cpu().stop_kind == lift::HostStopKind::None);
    LIFT_CHECK(h.f.m.cpu().stop_why == lift::kPresenterWindowClosedWhy);
    if (h.f.m.cpu().stop_why == nullptr) std::fprintf(stderr, "%s: stop_why 为空\n", who);
}

}  // namespace

int main() {
    using namespace lift_test;

    // ---- ① 泵之后观察到 stop：`Stopped` + 逐字 stop_why + !running（改前是 UntilEa）----
    {
        g_current_case = "message-pump-stop/stop-after-pump";
        Harness h;
        const bool ok = h.setup();
        LIFT_CHECK(ok);
        if (ok) {
            h.stop_on_pump = true;
            const lift::RunResult r = h.callShim(h.peek_stub, {h.msg_ea, 0u, 0u, 0u, 1u});
            LIFT_CHECK(h.sink->boundary_pumps >= 1);  // 边界泵真的跑过 —— 但没能满足断言
            LIFT_CHECK(h.pumps == 1);
            LIFT_CHECK(!h.waits.empty());
            if (!h.waits.empty()) LIFT_CHECK(h.waits.back() == 0u);
            LIFT_CHECK(h.running_when_pumped);  // stop 变真那一刻 cpu.running 仍真 ⇒ 之后才被观察
            LIFT_CHECK(r.reason == lift::StopReason::Stopped);
            LIFT_CHECK(r.detail.find("present: 窗口关闭") != std::string::npos);
            stopTriple(h, "stop-after-pump");
        }
    }

    // ---- ② Peek 的泵是非阻塞的（wait_ms == 0；⛔ 不断 4 ms / 不断次数）----
    {
        g_current_case = "message-pump-stop/peek-nonblocking";
        Harness h;
        const bool ok = h.setup();
        LIFT_CHECK(ok);
        if (ok) {
            const lift::RunResult r = h.callShim(h.peek_stub, {h.msg_ea, 0u, 0u, 0u, 1u});
            LIFT_CHECK(h.pumps == 1);
            LIFT_CHECK(!h.waits.empty());
            if (!h.waits.empty()) LIFT_CHECK(h.waits.back() == 0u);
            LIFT_CHECK(r.reason == lift::StopReason::UntilEa);  // 没有关窗 ⇒ 正常跑到哨兵
        }
    }

    // ---- ③ Get 的阻塞泵（wait_ms == 5）+ 关窗后不 abort ----
    {
        g_current_case = "message-pump-stop/get-stop";
        Harness h;
        const bool ok = h.setup();
        LIFT_CHECK(ok);
        if (ok) {
            h.stop_on_pump = true;
            const lift::RunResult r = h.callShim(h.get_stub, {0u, 0u, 0u, h.msg_ea});
            LIFT_CHECK(h.pumps == 1);
            LIFT_CHECK(!h.waits.empty());
            if (!h.waits.empty()) LIFT_CHECK(h.waits.back() == 5u);
            LIFT_CHECK(r.reason == lift::StopReason::Stopped);  // get 返回 false + 不 abort
            stopTriple(h, "get-stop");
        }
    }

    // ---- ④ Dispatch 不泵（负向守卫）----
    {
        g_current_case = "message-pump-stop/dispatch-no-pump";
        Harness h;
        const bool ok = h.setup();
        LIFT_CHECK(ok);
        if (ok) {
            lift::WinMessage m;
            m.hwnd = 0x0000DEADu;
            m.message = 0x0400u;  // WM_USER（没有窗口 ⇒ 落 DefWindowProc）
            h.f.m.cpu().windows->post(m);
            (void)h.callShim(h.dispatch_stub, {h.msg_ea});
            LIFT_CHECK(h.pumps == 0);  // Dispatch 不碰宿主事件泵
            LIFT_CHECK(h.f.m.cpu().running);
        }
    }

    // ---- ⑤ 观察点写 host_stop_reason（只装 controlStopReason()）----
    {
        g_current_case = "message-pump-stop/host-stop-reason";
        Harness h;
        const bool ok = h.setup();
        LIFT_CHECK(ok);
        if (ok) {
            h.sink->stop = true;
            h.sink->control = true;
            lift::noteHostStopIfRequested(h.f.m.cpu());
            LIFT_CHECK(!h.f.m.cpu().running);
            LIFT_CHECK(h.f.m.cpu().host_stop_reason != nullptr);
            if (h.f.m.cpu().host_stop_reason != nullptr) {
                // ⛔ 不用 `==` 比字面量（那是指针比较）：这里要的是**内容**。
                LIFT_CHECK(std::strcmp(h.f.m.cpu().host_stop_reason, "window-closed") == 0);
            }
            stopTriple(h, "host-stop-reason");
        }
    }

    // ---- ⑥ SC2060：停机只能来自 guest 的关窗链（DestroyWindow → WM_DESTROY → PostQuit → 退出）----
    //   ★ 为什么这条必须在（`.tmp/close-sc2060/analysis.md`）：宿主过去对 X 有一条 3 帧 / 500 ms
    //     的看门狗，它会在 guest 的消息泵轮到 `WM_CLOSE` 之前 `requestStop()` + 代造 `WM_QUIT`
    //     ⇒ 引擎的 `_ShowDialog(3)` 二次确认框永远不出现。删掉看门狗之后，**唯一**的停机理必须是
    //     guest 自己的关窗链。本条用**一次 run** 把那条链从头走到尾（与引擎同形：窗口由 guest 的
    //     `CreateWindowExA` 建、WndProc 是 guest 代码）：
    //       RegisterClassExA → CreateWindowExA → DestroyWindowA（同步 WM_DESTROY ⇒ PostQuitMessageA）
    //       → GetMessageA 拿到 WM_QUIT（返回 0，**不 abort**）→ guest 自己 ExitProcess(0) ⇒ Stopped。
    //   判据：上面每一步都发生过（WndProc 看到的消息 = WM_DESTROY；窗口真的没了；exit_code=0），
    //     且**没有**任何宿主 stop 参与（`stop_why` / `host_stop_reason` 保持 nullptr、
    //     `stop_kind == None`、假 sink 的 stop 从未被置位）。
    {
        g_current_case = "message-pump/guest-destroy-stops";
        Harness h;
        const bool ok = h.setup();
        LIFT_CHECK(ok);
        if (ok) {
            lift::registerProcessShims(h.f.m.shims());
            const std::uint32_t reg_stub = h.f.use("user32", "RegisterClassExA");
            const std::uint32_t create_stub = h.f.use("user32", "CreateWindowExA");
            const std::uint32_t destroy_stub = h.f.use("user32", "DestroyWindow");
            const std::uint32_t quit_stub = h.f.use("user32", "PostQuitMessage");
            const std::uint32_t exit_stub = h.f.use("kernel32", "ExitProcess");
            LIFT_CHECK_NE_U32(reg_stub, 0u);
            LIFT_CHECK_NE_U32(create_stub, 0u);
            LIFT_CHECK_NE_U32(destroy_stub, 0u);
            LIFT_CHECK_NE_U32(quit_stub, 0u);
            LIFT_CHECK_NE_U32(exit_stub, 0u);

            const std::uint32_t proc_ea = lift_fixture::kCodeBase + 0x800u;
            const std::uint32_t seen_slot = h.f.zeroData(4);   // WndProc 最近看到的消息
            const std::uint32_t hwnd_slot = h.f.zeroData(8);   // [+0]=hwnd，[+4]=GetMessageA 返回值
            const std::uint32_t msg_ea = h.f.zeroData(28);
            const std::uint32_t cls_ea = h.f.zeroData(0x30);   // WNDCLASSEXA
            const std::uint32_t cls_name = h.f.cstr("WinnerClose2060");
            const std::uint32_t title = h.f.cstr("close");
            // WNDCLASSEXA.lpfnWndProc = +8、lpszClassName = +40（与 tests/user32_window.cpp 同一布局）。
            h.f.m.mem().wr32(cls_ea + 8u, proc_ea);
            h.f.m.mem().wr32(cls_ea + 40u, cls_name);

            // guest WndProc：记录 msg；WM_DESTROY(2) ⇒ PostQuitMessage(0)；return 0（ret 16）。
            lift_fixture::Asm proc2(proc_ea);
            proc2.u8(0x8B); proc2.u8(0x44); proc2.u8(0x24); proc2.u8(0x08);  // mov eax,[esp+8]
            proc2.u8(0xA3); proc2.u32(seen_slot);                            // mov [seen_slot],eax
            proc2.u8(0x83); proc2.u8(0xF8); proc2.u8(0x02);                  // cmp eax,2
            proc2.u8(0x75); proc2.u8(0x07);                                  // jne +7
            proc2.u8(0x6A); proc2.u8(0x00);                                  // push 0
            proc2.callRel(quit_stub);                                        // call PostQuitMessage
            proc2.u8(0x31); proc2.u8(0xC0);                                  // xor eax,eax
            proc2.retImm16(16);
            std::string err;
            LIFT_CHECK(h.f.m.placeCode(proc_ea, proc2.b.data(), proc2.b.size(), &err));

            // 一次 run 走完整条链。
            lift_fixture::Asm a;
            a.pushImm(cls_ea);                       // RegisterClassExA(&class)
            a.callRel(reg_stub);
            // CreateWindowExA：stdcall 逆序压栈（lpParam … exstyle）。
            a.pushImm(0);                            // lpParam
            a.pushImm(0);                            // hInstance
            a.pushImm(0);                            // hMenu
            a.pushImm(0);                            // parent
            a.pushImm(480);                          // h
            a.pushImm(640);                          // w
            a.pushImm(0);                            // y
            a.pushImm(0);                            // x
            a.pushImm(0x00C00000u);                  // style（WS_CAPTION：客户区不会缩成 0）
            a.pushImm(title);
            a.pushImm(cls_name);
            a.pushImm(0);                            // exstyle
            a.callRel(create_stub);
            a.u8(0xA3); a.u32(hwnd_slot);            // mov [hwnd_slot],eax
            // DestroyWindowA(hwnd) ⇒ shim 同步发 WM_DESTROY ⇒ guest WndProc 里 PostQuitMessage。
            a.u8(0xA1); a.u32(hwnd_slot);            // mov eax,[hwnd_slot]
            a.u8(0x50);                              // push eax
            a.callRel(destroy_stub);
            // GetMessageA(&msg, 0, 0, 0)：队尾的 WM_QUIT ⇒ 返回 0（**不 abort**）。
            a.pushImm(0);                            // wMsgFilterMax
            a.pushImm(0);                            // wMsgFilterMin
            a.pushImm(0);                            // hWnd
            a.pushImm(msg_ea);                       // lpMsg
            a.callRel(h.get_stub);
            a.u8(0xA3); a.u32(hwnd_slot + 4u);       // 随手记下 GetMessageA 的返回值（=0）
            // guest 自己退出主循环（引擎 Command_Exit 那一跳）。
            a.pushImm(0);
            a.callRel(exit_stub);
            a.ret();
            LIFT_CHECK(h.f.m.placeCode(lift_fixture::kCodeBase, a.b.data(), a.b.size(), &err));
            h.f.rearmStack();
            h.f.m.cpu().eip = lift_fixture::kCodeBase;
            lift::RunOptions opt;
            opt.until_ea = kSentinel;
            opt.max_insns = 512;
            const lift::RunResult r = h.f.m.run(opt);

            // ① 收口 = guest 自己 ExitProcess ⇒ Stopped（**不是**宿主 stop）。
            LIFT_CHECK(r.reason == lift::StopReason::Stopped);
            LIFT_CHECK(r.ok());
            LIFT_CHECK(r.detail.find("ExitProcess") != std::string::npos);
            LIFT_CHECK(h.f.m.cpu().shim.exit_code == 0u);
            LIFT_CHECK(h.f.m.cpu().stop_why == nullptr);
            LIFT_CHECK(h.f.m.cpu().host_stop_reason == nullptr);
            LIFT_CHECK(h.f.m.cpu().stop_kind == lift::HostStopKind::None);
            LIFT_CHECK(!h.sink->stop);
            // ② 链上的每一步都真的发生过。
            LIFT_CHECK(h.f.m.cpu().windows->find(h.f.m.mem().rd32(hwnd_slot)) == nullptr);  // 窗口没了
            LIFT_CHECK(h.f.m.cpu().windows->windowCount() == 0);
            LIFT_CHECK_EQ_U32(h.f.m.mem().rd32(seen_slot), 2u);  // WndProc 最后看到 WM_DESTROY
            LIFT_CHECK_EQ_U32(h.f.m.mem().rd32(hwnd_slot + 4u), 0u);  // GetMessageA 返回 0（WM_QUIT）
        }
    }

    return finish("message-pump");
}
