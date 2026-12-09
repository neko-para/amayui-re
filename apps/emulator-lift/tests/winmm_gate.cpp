// emulator-lift · UI 硬闸的 pure 守卫（设计 v2 §2.6 / 拆单 #5 的机制部分）
//
// 判据（红了意味着什么）：
//   ① `winmm-host-ui-gate/loud-stop`（PeekMessageA，A 类）：非 owner、非 feeder 的宿主线程调它
//      ⇒ **响亮停**（`running==false` + `Trap` + `stop_why` 含 `host-ui-gate`），且
//      `windowOffThread()==0`（停之前**一次都没碰 wm** —— 比"sink 零调用"覆盖更宽）。
//   ② `winmm-host-ui-gate/loud-stop-modal`（MessageBoxA，B 类 Modal）：同样停；
//      `showSystemMessageBox` **0 次**（今天 = 1）。
//   ③ `winmm-host-ui-gate/loud-stop-cursor`（SetCursorPos，B 类 Cursor）：同样停；
//      `enabled_queries == 0` 且 `warp_calls == 0`（停必须早于"问宿主要不要挪光标"）。
//   ④ `winmm-host-ui-gate/loud-stop-dialog`（`_ShowDialog@12`，id=3）：同样停；系统框 0 次、
//      `cancelCloseRequest` 0 次（门必须在入口 —— 策略短路分支也会产生宿主副作用）。
//   ⑤ `winmm-host-ui-gate/null-wm-a`：`windows == nullptr` 的 A 类 ⇒ LoudStop，reason 点名 `windows`。
//   ⑥ `winmm-host-ui-gate/null-wm-modal`：`windows == nullptr` 的 Modal ⇒ **Allowed**（落回今天的
//      headless 语义：`running` 仍真 + 返回默认值）。
//   ⑦ `winmm-host-ui-gate/null-wm-cursor`：`windows == nullptr` 的 Cursor ⇒ LoudStop
//      （⛔ 不能落回 `requireWindows` 的 `shimAbort`）。
//   ⑧ `winmm-host-ui-gate/winmm-null-wm-modal`：**`guest_thread_is_main == false`** + `windows == nullptr`
//      + Modal ⇒ LoudStop（设计 §2.6：winmm 的 B 类是 LoudStop，null 分支不能先判 Allowed）。
//   ⑨ `winmm-host-ui-gate/winmm-offthread-a`：**`windows != nullptr`** + `guest_thread_is_main == false`
//      + owner 线程的 A 类（PeekMessageA）⇒ LoudStop，且 `stop_why == kHostGateOffThreadWhy`
//      （= ⓪ 的 reason，⛔ 不是 `windows 为空`）。★ 这条才是 ⓪ 对 A 类的**判别性**用例：
//      删掉 ⓪ 后 `onOwnerThread()` 会走 ② 的 Allowed，`checkLoudStop` 当场红。
//      ★ 主线程（`guest_thread_is_main == true`）+ `windows == nullptr` 的 Modal 仍是 Allowed
//      —— 由 ⑥ 原样保留（前置只对非主线程生效）。
//
// ★ 诚实边界（`design-review.md` §0 / `analysis-gate.md` §5.2）：
//   生产里今天只有主线程 + audio feeder 两条执行流，**winmm 臂的可达性 = 0**。本用例复现的是门
//   **唯一消费的那个性质**：一份 `X86` 拷贝在"非 owner、非 feeder"的宿主线程上执行。它**不**声称
//   winmm runner 的 `fs_base` / `esp` / `thread_id` / TEB 正确（那是 `winmm-second-context` 的事）。
//
// ★ 为什么直接 `shims.invoke()` 而不是任何 run loop：解释器 run loop 起始处会把
//   `WindowManager` 的 owner 改回**当前线程**（`machine.cpp`）⇒ 走 `run` 就把"非 owner"这一维消掉了。
//   ★ 批次 2c：`Bare` 本来就没有 run loop，这一维仍是判据（`windows_` 的 owner 由用例显式设）。
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "check.h"
#include "fake_x86.h"
#include "win32-obj/host_thread_gate.h"
#include "win32-obj/host_window.h"
#include "host/message_box.h"
#include "host/present.h"
#include "win32-shim/register.h"

namespace {

constexpr std::uint32_t kMsgBase = 0x00420000u;

// 门的"宿主侧缝"测试替身：每个副作用都单独计数（5 条断言各自独立红，不是靠一条兜底）。
struct FakeGateSink final : lift::PresentSink {
    bool submitFrame(const lift::SurfaceArena&, const lift::GuestSurface&, std::string*) override {
        return true;
    }
    bool showSystemMessageBox(const lift::ModalSpec&, std::uint32_t* result) override {
        ++show_calls;
        if (result) *result = 1;  // 系统框"选了第一个按钮"（只在门失效时才会被走到）
        return true;
    }
    void cancelCloseRequest() override { ++cancel_calls; }
    bool hostCursorWarpEnabled() const override {
        ++enabled_queries;
        return true;
    }
    bool hostCursorWarp(int /*guest_client_x*/, int /*guest_client_y*/) override {
        ++warp_calls;
        return true;
    }

    mutable int enabled_queries = 0;
    int show_calls = 0;
    int warp_calls = 0;
    int cancel_calls = 0;
};

// 取一个"不属于当前线程"的 `thread::id`：另起线程取、join 之后再调用门（join 到门之间不创建
// 任何线程 ⇒ POSIX / Win32 都不会把这个 id 复用给当前线程）。
std::thread::id foreignThreadId() {
    std::thread::id id;
    std::thread t([&id] { id = std::this_thread::get_id(); });
    t.join();
    return id;
}

// 直接走注册表（`prepareLocked` + `GuestToken::Guard` + fn），⛔ 不经过任何 run loop。
// ★ 批次 2c：`Bare` 的 `invoke` 固定用夹具自己的 `cpu`；这里要调一份**拷贝**（模拟另一个上下文），
//   所以照同一栈约定铺帧，再把 `running` / `stop_kind` 按一轮 run 的起点重置。
std::uint32_t invokeShim(lift_fixture::Bare& b, lift::X86& cpu, const char* module, const char* name,
                         std::initializer_list<std::uint32_t> args) {
    lift::ShimDef* def = b.shims.findMutable(module, name);
    if (def == nullptr || def->fn == nullptr) {
        LIFT_CHECK(false);
        return 0;
    }
    // 主栈内铺一帧：`[esp]` = 返回地址（invoke 会读它做 trace），`[esp+4+4i]` = 参数。
    cpu.esp() = b.layout.stack_top - 8u - 4u * static_cast<std::uint32_t>(args.size());
    b.mem.wr32(cpu.esp(), lift_fixture::kSentinel);
    std::uint32_t at = cpu.esp() + 4u;
    for (const std::uint32_t v : args) {
        b.mem.wr32(at, v);
        at += 4u;
    }
    cpu.running = true;
    cpu.stop_kind = lift::HostStopKind::None;
    b.shims.invoke(cpu, *def);
    return cpu.eax();
}

void checkLoudStop(const lift::X86& cpu, const char* who) {
    LIFT_CHECK(!cpu.running);
    LIFT_CHECK(cpu.stop_kind == lift::HostStopKind::Trap);
    LIFT_CHECK(cpu.stop_why != nullptr);
    if (cpu.stop_why != nullptr) {
        LIFT_CHECK(std::strstr(cpu.stop_why, "host-ui-gate") != nullptr);
    } else {
        std::fprintf(stderr, "%s: stop_why 为空\n", who);
    }
}

}  // namespace

int main() {
    using namespace lift_test;

    // ---- 主夹具：`Bare`（裸 X86 + 服务对象）+ 真 `ShimRegistry` + 假 sink；窗口在**主线程**先建好 ----
    lift_fixture::Bare f;
    LIFT_CHECK(f.ok);
    if (!f.ok) return finish("winmm-host-ui-gate");
    lift::registerUser32WindowShims(f.shims);
    lift::registerUser32MenuShims(f.shims);
    lift::registerUser32InputShims(f.shims);
    lift::registerAgercShims(f.shims);

    auto* sink = new FakeGateSink();
    f.presenter().setSink(std::unique_ptr<lift::PresentSink>(sink));
    f.cpu.windows->createWindow("GateTest", 0x10000000u, 0, 0, 0, 1280, 720, 0);
    const std::uint32_t msg_ea = f.zero(28);
    const std::uint32_t text_ea = f.cstr("gate-text");
    const std::uint32_t cap_ea = f.cstr("gate-caption");

    // 造"当前线程不是 owner"（★ join 之后到门调用之间不创建线程 ⇒ id 不被复用）。
    f.cpu.windows->setOwnerThread(foreignThreadId());
    f.cpu.windows->resetOffThread();

    // ---- ① PeekMessageA（A 类）----
    {
        g_current_case = "winmm-host-ui-gate/loud-stop";
        lift::X86 ctx = f.cpu;  // 主 cpu 的整份拷贝 = "另一个上下文"（windows != nullptr）
        LIFT_CHECK(ctx.windows != nullptr);  // 明确：这不是靠 null 兜底
        const int show_before = sink->show_calls;
        invokeShim(f, ctx, "user32", "PeekMessageA", {msg_ea, 0u, 0u, 0u, 1u});
        checkLoudStop(ctx, "peek");
        LIFT_CHECK(f.windows_.offThread() == 0);  // 停之前一次都没碰 wm
        LIFT_CHECK(sink->show_calls == show_before);
        f.cpu.windows->resetOffThread();
    }

    // ---- ② MessageBoxA（Modal）----
    {
        g_current_case = "winmm-host-ui-gate/loud-stop-modal";
        lift::X86 ctx = f.cpu;
        const int show_before = sink->show_calls;
        invokeShim(f, ctx, "user32", "MessageBoxA", {0u, text_ea, cap_ea, 0u});
        checkLoudStop(ctx, "messagebox");
        LIFT_CHECK(sink->show_calls == show_before);  // 今天（门失效时）= +1
    }

    // ---- ③ SetCursorPos（Cursor）----
    {
        g_current_case = "winmm-host-ui-gate/loud-stop-cursor";
        lift::X86 ctx = f.cpu;
        const int enabled_before = sink->enabled_queries;
        const int warp_before = sink->warp_calls;
        invokeShim(f, ctx, "user32", "SetCursorPos", {10u, 20u});
        checkLoudStop(ctx, "setcursorpos");
        LIFT_CHECK(sink->enabled_queries == enabled_before);  // 停必须早于"问宿主要不要挪光标"
        LIFT_CHECK(sink->warp_calls == warp_before);
    }

    // ---- ④ _ShowDialog@12（Modal，id=3）----
    {
        g_current_case = "winmm-host-ui-gate/loud-stop-dialog";
        lift::X86 ctx = f.cpu;
        const int show_before = sink->show_calls;
        const int cancel_before = sink->cancel_calls;
        invokeShim(f, ctx, "agerc", "_ShowDialog@12", {3u, 0u, 0u});
        checkLoudStop(ctx, "showdialog");
        LIFT_CHECK(sink->show_calls == show_before);
        LIFT_CHECK(sink->cancel_calls == cancel_before);
    }

    // ---- ⑤⑥⑦ `windows == nullptr` 的三类分策（**第二份不装 sink 的 `Bare`**）----
    {
        lift_fixture::Bare f2;
        LIFT_CHECK(f2.ok);
        if (!f2.ok) return finish("winmm-host-ui-gate");
        lift::registerUser32WindowShims(f2.shims);
        lift::registerUser32MenuShims(f2.shims);
        lift::registerUser32InputShims(f2.shims);
        const std::uint32_t msg2 = f2.zero(28);

        // ⑤ A 类 ⇒ LoudStop（reason 点名 windows）
        g_current_case = "winmm-host-ui-gate/null-wm-a";
        {
            lift::X86 ctx = f2.cpu;
            ctx.windows = nullptr;
            invokeShim(f2, ctx, "user32", "PeekMessageA", {msg2, 0u, 0u, 0u, 1u});
            checkLoudStop(ctx, "null-wm-a");
            LIFT_CHECK(ctx.stop_why != nullptr && std::strstr(ctx.stop_why, "windows") != nullptr);
        }

        // ⑥ Modal ⇒ Allowed（running 仍真 + 返回默认值；没有 sink ⇒ headless 分支）
        g_current_case = "winmm-host-ui-gate/null-wm-modal";
        {
            lift::X86 ctx = f2.cpu;
            ctx.windows = nullptr;
            const std::uint32_t got =
                invokeShim(f2, ctx, "user32", "MessageBoxA", {0u, 0u, 0u, 0u});
            LIFT_CHECK(ctx.running);  // Allowed：落回今天的行为
            LIFT_CHECK(ctx.stop_why == nullptr);
            const lift::ModalSpec spec = lift::makeMessageBoxSpec(0u, std::string(), std::string());
            LIFT_CHECK(got == lift::modalDefaultResult(spec));
        }

        // ⑦ Cursor ⇒ LoudStop（不落到 requireWindows 的 abort）
        g_current_case = "winmm-host-ui-gate/null-wm-cursor";
        {
            lift::X86 ctx = f2.cpu;
            ctx.windows = nullptr;
            invokeShim(f2, ctx, "user32", "SetCursorPos", {10u, 20u});
            checkLoudStop(ctx, "null-wm-cursor");
            LIFT_CHECK(ctx.stop_why != nullptr && std::strstr(ctx.stop_why, "windows") != nullptr);
        }

        // ⑧ 非主线程（winmm 形态：`guest_thread_is_main=false`）+ `windows==nullptr` + Modal
        //   ⇒ **LoudStop**。★ 这是设计 §2.6 的 winmm 列；null 分支的 Modal-Allowed 只给主线程。
        g_current_case = "winmm-host-ui-gate/winmm-null-wm-modal";
        {
            lift::X86 ctx = f2.cpu;
            ctx.windows = nullptr;
            ctx.guest_thread_is_main = false;
            const std::uint32_t got =
                invokeShim(f2, ctx, "user32", "MessageBoxA", {0u, 0u, 0u, 0u});
            checkLoudStop(ctx, "winmm-null-wm-modal");
            LIFT_CHECK(got == 0u);  // LoudStop 返回 0（⛔ 不走 headless 默认值）
        }

        // ⑨ A 类的**判别性**形态：`windows != nullptr` + owner 线程（`f2` 的 WindowManager 没有
        //   显式 owner ⇒ `onOwnerThread()` 恒真），只把 `guest_thread_is_main` 置 false。
        //   ⇒ 删掉 ⓪ 后 ② 会放行（Allowed）；有 ⓪ 才 LoudStop，且 reason 必须是 ⓪ 的那一条。
        g_current_case = "winmm-host-ui-gate/winmm-offthread-a";
        {
            lift::X86 ctx = f2.cpu;
            LIFT_CHECK(ctx.windows != nullptr);
            LIFT_CHECK(ctx.windows->onOwnerThread());  // 主线程是 owner ⇒ 没 ⓪ 就会走 ② 的 Allowed
            ctx.guest_thread_is_main = false;
            invokeShim(f2, ctx, "user32", "PeekMessageA", {msg2, 0u, 0u, 0u, 1u});
            checkLoudStop(ctx, "winmm-offthread-a");
            LIFT_CHECK(ctx.stop_why != nullptr &&
                       std::strcmp(ctx.stop_why, lift::kHostGateOffThreadWhy) == 0);
            LIFT_CHECK(ctx.stop_why == nullptr || std::strstr(ctx.stop_why, "windows 为空") == nullptr);
        }
    }

    return finish("winmm-host-ui-gate");
}
