// emulator-lift · 宿主 UI 硬闸（设计 v2 §2.6 / 拆单 #5 的**机制**部分）
//
// ★ 一句话：**所有会碰宿主 UI 状态（`WindowManager` / 宿主光标 / 系统对话框）的 shim 入口**，
//   先问一句"当前线程有没有资格碰它"，没有资格就**响亮停**（`Trap`）而不是静默竞争。
//
// ★ 它为什么不依赖线程改造（`.tmp/winmm-pump-gate/analysis-gate.md` §1.1）：
//   判据 = **宿主的 guest 上下文身份**（`cpu.guest_thread_is_main`）+ **宿主线程身份**
//   （`WindowManager::onOwnerThread()`）+ **feeder 线程身份**（`AudioEngine::onFeederThread()`）。
//   前两者今天都已存在且在产线路径上（`guest_thread_is_main` 由 P3 的 `WinmmContext` 置 false）；
//   ⇒ 不需要第二 guest 线程 / 第二 `X86` / `WinmmTimerService` / 跨线程 CS / `Clock` seqlock。
//   ⚠ 诚实边界：生产里今天只有主线程 + audio feeder 两条执行流，**winmm 那一臂没有消费者**
//   （`design-review.md` §0）。本闸交付的是「判据 + 未来线程的前置」，不是「winmm 已被关住」。
//
// ★ 判定表（**唯一一份**；顺序就是优先级）：
//
//   | 条件（按序）                                              | HostQueue | Modal     | Cursor    |
//   |-----------------------------------------------------------|-----------|-----------|-----------|
//   | `!cpu.guest_thread_is_main`（winmm / 第二 guest 上下文）    | LoudStop  | LoudStop  | LoudStop  |
//   | `cpu.windows == nullptr`                                   | LoudStop  | Allowed   | LoudStop  |
//   | `cpu.windows->onOwnerThread()`                             | Allowed   | Allowed   | Allowed   |
//   | `cpu.audio != nullptr && cpu.audio->onFeederThread()`      | LoudStop  | Degrade   | Degrade   |
//   | 其余（winmm / 测试线程 / 无 audio）                         | LoudStop  | LoudStop  | LoudStop  |
//
//   · `owner_ == std::thread::id{}` ⇒ `onOwnerThread()` 恒真（`host_window.h:132-134`）
//     ⇒ **没有 owner 的纯夹具不会被误停**。
//   · `windows == nullptr` 的 A 类从「降级 0 / 裸解引用 / `shimAbort`」统一成 **Trap**
//     （有意口径统一，见 `design-review.md` §2.3 末尾；生产路径不可达：两条臂都无条件装配 wm）。
//   · Cursor 的 null 为什么也 LoudStop（`design-review.md` §1.1 #8 的修正）：Allowed 会落回
//     `requireWindows` 的 `shimAbort`，与"安全早退"相反。
//   · Modal 的 null 为什么 Allowed：`MessageBoxA` / `_ShowDialog@12` 的 headless 语义是
//     **文档化**的（没有 wm 也能返回默认值），把它改成停是零收益的口径变化。
//     ★ 但它只对**主线程**成立：`!cpu.guest_thread_is_main` 必须**先**判（设计 §2.6 的 winmm 列是
//     LoudStop，而 `WinmmContext` 恰好 `windows == nullptr`）⇒ null 分支不能先把 Modal 判 Allowed。
//     这条前置对 audio feeder 无影响：它的 `guest_thread_is_main` 仍是 true（P3-2 未改 audio 装配）。
//
// ★ LoudStop 只做三件事：置 `running=false` / `stop_kind=Trap` / 写共享 `stop_why` + 一行 stderr。
//   ⛔ **不** `++cpu.shim.unimplemented_calls`（那是"未实现导入"的账，会被读成缺口）。
//   ★ 摘要里会显示 `stop : unimplemented-slot`（`Trap` 在两条臂上的统一名字）—— 这是**已知的
//     措辞偏差**（UI 闸不是"未实现的槽"）；归因看 `detail` 的 `host-ui-gate:` 与这行 stderr。
//
// ★ stderr 前缀用中性的 `host-ui-gate:`，⛔ 不用设计文本里的 `winmm:`：同一个停也会从
//   audio feeder（A 类）或测试上下文发生 ⇒ 写 "winmm" 会把归因指向一条当时可能不存在的线程。
//
// ★ 热路径（`PeekMessageA`，REIGN 一帧 318k 次，`docs/03-emulator/perf-reign-move.md:104`）：
//   owner 路径的成本 = 一次 `cpu.windows` load + 一次 `owner_` load + 一次 `get_id()` + 比较。
//   ⛔ **不要**把它加进 `peekShimFastAllowed`（那是"能不能直呼"的资格判据）；门只放 shim 体内。
#pragma once

#include <cstdint>
#include <cstdio>

#include "runtime/audio.h"       // AudioEngine::onFeederThread()
#include "runtime/host_window.h"  // WindowManager::onOwnerThread()
#include "runtime/x86.h"

namespace lift {

// 入口类别只决定两件事：① feeder 上 Degrade 还是 LoudStop；② `windows == nullptr` 怎么办。
enum class HostGateClass : std::uint8_t {
    HostQueue,  // A：解引用 wm（队列 / 定时器 / 窗口 / 输入 / 字体）
    Modal,      // B：系统对话框（MessageBoxA / _ShowDialog@12）
    Cursor,     // B：先写 guest 虚拟光标、再碰宿主光标（SetCursorPos）
};

enum class HostGateDecision : std::uint8_t { Allowed, Degrade, LoudStop };

// 两条**共享字面量**（静态存储期 ⇒ 收口时读得到；⛔ 不把 api 名拼进去：API 名只在 stderr 行）。
inline constexpr char kHostGateOffThreadWhy[] =
    "host-ui-gate: 宿主 UI 入口在主线程之外被调用（本线只建模主线程的 UI）";
inline constexpr char kHostGateNoWindowWhy[] = "host-ui-gate: cpu.windows 为空（宿主 UI 入口无法工作）";

// LoudStop 的置停 + 一行 stderr（与 `trapUnimplemented` / `d3d9Trap` 同形；⛔ 不记未实现账）。
inline void hostGateLoudStop(X86& cpu, const char* api, const char* why) {
    cpu.running = false;
    cpu.stop_kind = HostStopKind::Trap;
    cpu.stop_why = why;
    std::fprintf(stderr, "[host-gate] %s: %s\n", api != nullptr ? api : "?", why);
    std::fflush(stderr);
}

// ⛔ 非 const：LoudStop 由本函数**一次**置停（置停 + 一行 stderr），
//    不留"返回 LoudStop 但调用点忘了置停"的路。
inline HostGateDecision hostThreadGate(X86& cpu, HostGateClass cls, const char* api) {
    // ⓪ 不是主线程的 guest 上下文（winmm 第二上下文 / 任何 `guest_thread_is_main == false`）：
    //   **所有类**一律 LoudStop（设计 §2.6 的 winmm / 其它列），且必须早于 ① 的 null 分支 ——
    //   `WinmmContext` 的 `windows == nullptr`，若先走 null 分支就会把 Modal 判成 Allowed。
    //   ★ `audio_feeder` 的 `guest_thread_is_main` 仍是 true（P3-2：本阶段不改 audio 装配）
    //   ⇒ ③ 的 feeder 分策不受影响。
    if (!cpu.guest_thread_is_main) {
        hostGateLoudStop(cpu, api, kHostGateOffThreadWhy);  // ⓪ 所有 class 同一条 reason
        return HostGateDecision::LoudStop;
    }
    // ① 没有窗口管理器：A / Cursor 停（无窗口 reason），Modal 允许（headless 语义是文档化的）。
    if (cpu.windows == nullptr) {
        if (cls != HostGateClass::Modal) {
            hostGateLoudStop(cpu, api, kHostGateNoWindowWhy);
            return HostGateDecision::LoudStop;
        }
        return HostGateDecision::Allowed;
    }
    // ② 主线程（owner；没有 owner 的纯夹具也走这一格）：放行。
    if (cpu.windows->onOwnerThread()) return HostGateDecision::Allowed;
    // ③ audio feeder：B 类（Modal / Cursor）保留今天的 Degrade（warn + 默认值 / 只写虚拟光标）；
    //    A 类从"静默碰 wm"改成停（设计 §2.6 的 A 类 feeder = LoudStop）。
    if (cpu.audio != nullptr && cpu.audio->onFeederThread() && cls != HostGateClass::HostQueue) {
        return HostGateDecision::Degrade;
    }
    // ④ 其余（feeder 的 A 类 / winmm / 测试线程 / 无 audio）：线程 reason。
    // ★ 这一条必须是**单独一条 `return LoudStop`**：`tools/mutate-check.mjs` 用它做
    //   "门对非主线程放行"的变异锚（改成 Allowed ⇒ `winmm-host-ui-gate` 多条断言同时红）。
    hostGateLoudStop(cpu, api, kHostGateOffThreadWhy);
    return HostGateDecision::LoudStop;
}

}  // namespace lift
