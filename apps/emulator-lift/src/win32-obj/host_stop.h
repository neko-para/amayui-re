// emulator-lift · 宿主 stop 的**观察点**（关窗 / ESC）——只放声明与共享字面量
//
// ★ 为什么需要它（`.tmp/winmm-pump-gate/design-review.md` §2.2 C）：
//   AOT 产品臂的块边界宿主泵被删之后（`aot_run.cpp`），`stopRequested()` 只剩两个观察点：
//   **Present 之后**（`d3d9.cpp` / `ddraw_surface.cpp` 的 `--max-frames` 块之后）与
//   **消息泵之后**（`PeekMessageA` / `WaitMessage` / `GetMessageA` 的 `get`）。
//   这两条都发生在 shim 里，拿不到 `AotRunResult` ⇒ 需要一条**宿主侧的 carry 通道**：
//   观察点写 `X86::host_stop_reason` / `stop_why`，收口时由 `AotHost::run` 拷进结果。
//
// ★ 为什么定义放 `host_window.cpp` 而不是新开一个 `.cpp`：
//   新增 `.cpp` 要改 `CMakeLists.txt` 的 `emulator-lift-runtime` 源列表（两条车道的撞点）。
//   本头文件只声明 `X86&`（前置声明）⇒ include 它的 TU 不需要拉进 `present.h` / `host_services.h`。
//
// ★ `kPresenterWindowClosedWhy` 必须是头文件里**唯一**一份 `inline constexpr char[]`：
//   普通关窗与「控制层关窗」靠 `cpu.stop_why == kPresenterWindowClosedWhy` 的**指针同一性**区分
//   （同一个 inline 变量在程序里只有一个地址）。⛔ 不要写成 `std::string` / 第二份字面量。
#pragma once

namespace lift {

struct X86;

// 普通关窗（没有控制层原因）的 `stop_why`：逐字沿用旧 AOT 块边界的文本
// （`aot_run.cpp` 的 `r.detail = "present: 窗口关闭"` / `machine.cpp` 同文本）。
inline constexpr char kPresenterWindowClosedWhy[] = "present: 窗口关闭";

// 关窗 / ESC 的宿主 stop 只在两个点被观察：Present 之后、消息泵之后。
// - 只对「本宿主装配的那份 `X86`」生效（`HostServices::ownsCpu`；feeder 的 `audio_cpu_` 副本被拒）。
// - 已停（`!running`）直接返回：不覆盖 `--max-frames` / trap / ExitProcess 的既有原因。
void noteHostStopIfRequested(X86& cpu);

}  // namespace lift
