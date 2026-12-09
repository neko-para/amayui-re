// emulator-lift · 消息泵 / 宿主 stop 的 pure 守卫（设计 v2 §4 / 拆单 #4）
//
// 判据（红了意味着什么）：
//   ① `message-pump-stop/stop-after-pump`：`PeekMessageA` 的空队列限频泵观察到关窗之后，
//      **本次 Peek 的宿主泵**必须把机停掉（`stop_why` 逐字 `present: 窗口关闭` + `!running`），
//      而不是"泵完了但没人看 stop"（改前跑 `UntilEa`）。
//   ② `message-pump-stop/peek-nonblocking`：Peek 的宿主泵拿到 `wait_ms == 0`
//      （Peek 是非阻塞语义；**只断 0**，⛔ 不断 4 ms 阈值 / 不断次数）。
//   ③ `message-pump-stop/get-stop`：`GetMessageA` 走 `WindowManager::get` 的**阻塞泵**
//      （`wait_ms == 5`），关窗后 `get` 返回 false、`shimGetMessageA` **不 abort**（停）。
//   ④ `message-pump-stop/dispatch-no-pump`：`DispatchMessageA` **不泵**宿主事件（负向守卫）。
//   ⑤ `message-pump-stop/host-stop-reason`：观察点写 `X86::host_stop_reason`
//      （只装 `controlStopReason()`；普通关窗靠 `stop_why` 的指针识别）。
//   ⑥ `message-pump/guest-destroy-stops`（★ SC2060）：**停机只能来自 guest 的关窗链** ——
//      guest `DestroyWindowA` → shim 同步发 `WM_DESTROY` → guest WndProc 里 `PostQuitMessageA(0)`
//      → `GetMessageA` 拿到 `WM_QUIT` 返回 0（**不 abort**）→ guest 自己 `ExitProcess(0)` ⇒ 停。
//      判据：全程宿主 `stopRequested()` 为假、`stop_why` / `host_stop_reason` 都不被写（⛔ 宿主
//      不许替 guest 决定停机）。红 ⇒ 又出现了"用户点 X ⇒ 无提示直接退出"的宿主抢跑。
//
// ★ 2C-A（2026-12-10）：执行面从解释器 `Machine::run` 改为**直调 shim**
//   （`BareFixture::invoke`）。所有观察点本来就在 **shim / WindowManager 里**：
//   `PeekMessageA` / `GetMessageA` / `dispatch` / `noteHostStopIfRequested` 都是厂商接口的
//   合同面 ⇒ 直调就能判，不需要块边界泵。**只删掉**了解释器独有的"块边界泵可以替测试停机"那半
//   —— 那是 `Machine::run` 的机制，不是 shim 的合同（`FakeSink::boundary_pumps` 随之删除）。
//   ⑥ 的 guest WndProc 回调改为**宿主侧驱动**（`GuestCallStack::resume`，与 gdi 的枚举回调同形）：
//   回调体不再是一段自造机器码，而是"读回调帧参数 → 按消息记账 → 返回 EAX"的宿主替身，
//   `PostQuitMessage` 仍经**真实 shim** 调用。
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "check.h"
#include "fake_x86.h"
#include "win32-obj/host_stop.h"
#include "win32-obj/host_window.h"
#include "host/present.h"
#include "win32-shim/register.h"

namespace {

// 假 sink：`stopRequested()` 由用例显式置位；`pumpHostEvents()` 不再是观察点（2C-A）。
struct FakeSink final : lift::PresentSink {
    bool stop = false;
    bool control = false;
    bool submitFrame(const lift::SurfaceArena&, const lift::GuestSurface&, std::string*) override {
        return true;
    }
    void pumpHostEvents() override {}
    bool stopRequested() const override { return stop; }
    const char* controlStopReason() const override { return control ? "window-closed" : nullptr; }
};

struct Harness {
    lift_fixture::Bare f;
    FakeSink* sink = nullptr;
    std::uint32_t msg_ea = 0;
    std::uint32_t seen_slot = 0;  // WndProc 替身把"最近看到的消息"写到这里（0 = 不记）
    std::vector<std::uint32_t> waits;
    int pumps = 0;
    bool stop_on_pump = false;

    bool setup() {
        if (!f.ok) return false;
        lift::registerUser32WindowShims(f.shims);
        msg_ea = f.zero(28);
        if (msg_ea == 0) return false;
        auto* s = new FakeSink();
        sink = s;
        f.presenter().setSink(std::unique_ptr<lift::PresentSink>(s));
        lift::WindowManager* wm = f.cpu.windows;
        wm->setHostEventPump([this](lift::X86&, std::uint32_t ms) {
            waits.push_back(ms);
            ++pumps;
            if (stop_on_pump) sink->stop = true;  // 泵「观察到」关窗（只有消息读点能走到这里）
        });
        return true;
    }

    // 一次直调；guest WndProc 回调由调用方驱动（`pumpWndProc` / `pumpWndProcQuit`）。
    std::uint32_t invoke(const char* module, const char* name,
                         std::initializer_list<std::uint32_t> args) {
        f.invoke(module, name, args);
        return f.cpu.eax();
    }

    // 把在飞的 WndProc 回调收口一次（不执行 guest）：读帧参数 `[esp+4..]`，返回 EAX = result。
    bool pumpWndProcOnce(std::uint32_t* msg_out, bool post_quit_on_destroy) {
        if (!f.cpu.calls || !f.cpu.calls->active()) return false;
        const std::uint32_t msg = f.mem.rd32(f.cpu.esp() + 8u);
        if (seen_slot != 0) f.mem.wr32(seen_slot, msg);
        if (msg_out != nullptr) *msg_out = msg;
        if (post_quit_on_destroy && msg == 2u) {  // WM_DESTROY
            f.invoke("user32", "PostQuitMessage", {0u});
        }
        std::string err;
        if (!f.resumeCallback(0u, &err)) {
            std::fprintf(stderr, "pumpWndProc: %s\n", err.c_str());
            return false;
        }
        return true;
    }
    // 一路收口到没有在飞的回调；返回最后一次 shim 的 EAX。
    std::uint32_t pumpWndProcAll(bool post_quit_on_destroy, bool* ok) {
        *ok = true;
        while (f.cpu.calls && f.cpu.calls->active()) {
            if (!pumpWndProcOnce(nullptr, post_quit_on_destroy)) {
                *ok = false;
                break;
            }
        }
        return f.cpu.eax();
    }
};

void stopTriple(const Harness& h, const char* who) {
    LIFT_CHECK(!h.f.cpu.running);
    LIFT_CHECK(h.f.cpu.stop_kind == lift::HostStopKind::None);
    LIFT_CHECK(h.f.cpu.stop_why == lift::kPresenterWindowClosedWhy);
    if (h.f.cpu.stop_why == nullptr) std::fprintf(stderr, "%s: stop_why 为空\n", who);
}

}  // namespace

int main() {
    using namespace lift_test;

    // ---- ① 泵之后观察到 stop：`!running` + 逐字 stop_why（读点 = PeekMessageA 自己）----
    {
        g_current_case = "message-pump-stop/stop-after-pump";
        Harness h;
        const bool ok = h.setup();
        LIFT_CHECK(ok);
        if (ok) {
            h.stop_on_pump = true;
            const std::uint32_t r = h.invoke("user32", "PeekMessageA", {h.msg_ea, 0u, 0u, 0u, 1u});
            LIFT_CHECK_EQ_U32(r, 0u);  // 队列空（泵之后仍没有匹配）
            LIFT_CHECK(h.pumps == 1);
            LIFT_CHECK(!h.waits.empty());
            if (!h.waits.empty()) LIFT_CHECK(h.waits.back() == 0u);
            LIFT_CHECK(!h.f.cpu.running);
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
            const std::uint32_t r = h.invoke("user32", "PeekMessageA", {h.msg_ea, 0u, 0u, 0u, 1u});
            LIFT_CHECK_EQ_U32(r, 0u);
            LIFT_CHECK(h.pumps == 1);
            LIFT_CHECK(!h.waits.empty());
            if (!h.waits.empty()) LIFT_CHECK(h.waits.back() == 0u);
            LIFT_CHECK(h.f.cpu.running);  // 没有关窗 ⇒ 不停机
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
            const std::uint32_t r = h.invoke("user32", "GetMessageA", {0u, 0u, 0u, h.msg_ea});
            LIFT_CHECK_EQ_U32(r, 0u);  // get 返回 false + 不 abort
            LIFT_CHECK(h.pumps == 1);
            LIFT_CHECK(!h.waits.empty());
            if (!h.waits.empty()) LIFT_CHECK(h.waits.back() == 5u);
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
            h.f.cpu.windows->post(m);
            h.invoke("user32", "DispatchMessageA", {h.msg_ea});
            LIFT_CHECK(h.pumps == 0);  // Dispatch 不碰宿主事件泵
            LIFT_CHECK(h.f.cpu.running);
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
            lift::noteHostStopIfRequested(h.f.cpu);
            LIFT_CHECK(!h.f.cpu.running);
            LIFT_CHECK(h.f.cpu.host_stop_reason != nullptr);
            if (h.f.cpu.host_stop_reason != nullptr) {
                // ⛔ 不用 `==` 比字面量（那是指针比较）：这里要的是**内容**。
                LIFT_CHECK(std::strcmp(h.f.cpu.host_stop_reason, "window-closed") == 0);
            }
            stopTriple(h, "host-stop-reason");
        }
    }

    // ---- ⑥ SC2060：停机只能来自 guest 的关窗链（DestroyWindow → WM_DESTROY → PostQuit → 退出）----
    //   ★ 为什么这条必须在（`.tmp/close-sc2060/analysis.md`）：宿主过去对 X 有一条 3 帧 / 500 ms
    //     的看门狗，它会在 guest 的消息泵轮到 `WM_CLOSE` 之前 `requestStop()` + 代造 `WM_QUIT`
    //     ⇒ 引擎的 `_ShowDialog(3)` 二次确认框永远不出现。删掉看门狗之后，**唯一**的停机理必须是
    //     guest 自己的关窗链。本条直调那条链（与引擎同形：窗口由 shim 的 `CreateWindowExA` 建、
    //     WndProc 的宿主替身按消息记账）：
    //       RegisterClassExA → CreateWindowExA（WM_CREATE 回调）→ DestroyWindowA（WM_DESTROY ⇒
    //       PostQuitMessageA）→ GetMessageA 拿到 WM_QUIT（返回 0，**不 abort**）→ ExitProcess(0)。
    //   判据：上面每一步都发生过（WndProc 看到的消息 = WM_DESTROY；窗口真的没了；exit_code=0），
    //     且**没有**任何宿主 stop 参与（`stop_why` / `host_stop_reason` 保持 nullptr、
    //     `stop_kind == None`、假 sink 的 stop 从未被置位）。
    {
        g_current_case = "message-pump/guest-destroy-stops";
        Harness h;
        const bool ok = h.setup();
        LIFT_CHECK(ok);
        if (ok) {
            lift::registerProcessShims(h.f.shims);
            h.f.initGuestCalls();  // WndProc 是 guest 回调：接上 GuestCallStack（不执行 guest）
            LIFT_CHECK(h.f.cpu.calls != nullptr);

            const std::uint32_t seen_slot = h.f.zero(4);   // WndProc 最近看到的消息
            const std::uint32_t result_slot = h.f.zero(8); // [+0]=hwnd，[+4]=GetMessageA 返回值
            const std::uint32_t msg_ea = h.f.zero(28);
            const std::uint32_t cls_ea = h.f.zero(0x30);   // WNDCLASSEXA
            const std::uint32_t cls_name = h.f.cstr("WinnerClose2060");
            const std::uint32_t title = h.f.cstr("close");
            LIFT_CHECK(seen_slot != 0 && result_slot != 0 && msg_ea != 0 && cls_ea != 0);
            h.seen_slot = seen_slot;
            // WNDCLASSEXA.lpfnWndProc = +8、lpszClassName = +40（与 tests/user32_window.cpp 同一布局）。
            h.f.mem.wr32(cls_ea + 8u, 0x00401000u);  // guest WndProc 的 EA（只作为身份，不执行）
            h.f.mem.wr32(cls_ea + 40u, cls_name);

            // ① RegisterClassExA(&class)
            const std::uint32_t atom = h.invoke("user32", "RegisterClassExA", {cls_ea});
            LIFT_CHECK_NE_U32(atom, 0u);

            // ② CreateWindowExA（stdcall 逆序 = 源码顺序的 12 个参数）⇒ 同步 WM_CREATE 回调
            h.invoke("user32", "CreateWindowExA",
                     {0u, cls_name, title, 0x00C00000u, 0u, 0u, 640u, 480u, 0u, 0u, 0u, 0u});
            bool pump_ok = false;
            const std::uint32_t hwnd = h.pumpWndProcAll(/*post_quit_on_destroy=*/true, &pump_ok);
            LIFT_CHECK(pump_ok);
            LIFT_CHECK_NE_U32(hwnd, 0u);
            LIFT_CHECK_EQ_U32(h.f.mem.rd32(seen_slot), 1u);  // WM_CREATE
            h.f.mem.wr32(result_slot, hwnd);

            // ③ DestroyWindowA(hwnd) ⇒ 同步 WM_DESTROY ⇒ WndProc 里 PostQuitMessage(0)
            h.invoke("user32", "DestroyWindow", {hwnd});
            pump_ok = false;
            h.pumpWndProcAll(/*post_quit_on_destroy=*/true, &pump_ok);
            LIFT_CHECK(pump_ok);
            LIFT_CHECK_EQ_U32(h.f.cpu.eax(), 1u);  // shim 的返回值（续延写回）
            LIFT_CHECK_EQ_U32(h.f.mem.rd32(seen_slot), 2u);  // WndProc 最后看到 WM_DESTROY

            // ④ GetMessageA(&msg, 0, 0, 0)：队尾的 WM_QUIT ⇒ 返回 0（**不 abort**）
            const std::uint32_t got = h.invoke("user32", "GetMessageA", {msg_ea, 0u, 0u, 0u});
            LIFT_CHECK_EQ_U32(got, 0u);
            h.f.mem.wr32(result_slot + 4u, got);

            // ⑤ guest 自己 ExitProcess(0)（引擎 Command_Exit 那一跳）
            h.invoke("kernel32", "ExitProcess", {0u});

            // 收口 = guest 自己 ExitProcess ⇒ 停（**不是**宿主 stop）。
            LIFT_CHECK(!h.f.cpu.running);
            LIFT_CHECK_EQ_U32(h.f.cpu.shim.exit_code, 0u);
            LIFT_CHECK(h.f.cpu.stop_why == nullptr);
            LIFT_CHECK(h.f.cpu.host_stop_reason == nullptr);
            LIFT_CHECK(h.f.cpu.stop_kind == lift::HostStopKind::None);
            LIFT_CHECK(!h.sink->stop);
            // ② 链上的每一步都真的发生过。
            LIFT_CHECK(h.f.cpu.windows->find(hwnd) == nullptr);  // 窗口没了
            LIFT_CHECK(h.f.cpu.windows->windowCount() == 0);
        }
    }

    return finish("message-pump");
}
