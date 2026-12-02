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
#include "runtime/host_stop.h"
#include "runtime/host_window.h"
#include "runtime/machine.h"
#include "runtime/present.h"
#include "shims/register.h"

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

    return finish("message-pump");
}
