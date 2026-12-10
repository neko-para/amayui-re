// emulator-lift · 输入应用层（★ SDL 真实事件与（机器内）注入的**唯一**汇合点）
//   ★ 2026-11-16：`--input-script` 的 CLI 入口已退役；注入侧只剩机器内 actuator 与 pure CTest 夹具
//     （见 `runtime/input_script.h` 头注）。
//
// ★ 为什么要有这一层（2026-11-08）：在它之前，"一次输入"的落地代码只存在于
//   `present_sdl.cpp` 的 `handleEvent` 里 —— 那是 SDL 回调，只有 OS 能喂它。于是
//   「把光标放到 Option 上点一下」必须靠窗口焦点 + 真实光标位置 + `SendInput`，不可脚本化。
//   现在两条来源都调用这里：**同一段代码**更新 `WindowManager` 的唯一状态（影子键电平 /
//   鼠标按钮位图 / 虚拟光标），并 post **同一组** `WM_*` 消息。guest 侧所有读点
//   （`GetAsyncKeyState` / `GetCursorPos` / `PeekMessageA`+`DispatchMessageA`）因此看到同一份状态。
//
// ★ 坐标口径：参数是 **guest 客户区坐标**（= 引擎的 1280×720 虚拟屏空间）。
//   `client → screen` 的换算**只有一处**：`WindowManager::setCursorClientPos`（加窗口原点），
//   `GetCursorPos` / `ScreenToClient` 读的就是它。⛔ 本层不另写一套映射。
//   SDL 的"窗口像素 → guest 客户区"映射仍留在 `present_sdl.cpp` 的 `mapMouse`（它需要窗口尺寸，
//   是 SDL 平台的属性）；注入脚本的坐标本来就是 guest 空间，不需要再过一次。
//
// ★ 来源与租约：见 `runtime/input_device.h` 的 `InputSource` / `Driver`（§3.2 / §3.4）。
//   本层负责「把一次输入交给设备 + 按 **电平转移** 投影消息」，不决定谁赢 ——
//   租约 / 来源的判定全在设备（`WindowManager` 只是同名转发）。
#pragma once

#include <cstdint>
#include <vector>

#include "core/lift_dev_control.h"  // 先定 `LIFT_DEV_CONTROL`（缺省 0），下面的 `#if` 才有一份判据
#include "win32-obj/host_window.h"
#include "win32-obj/input_device.h"
#if LIFT_DEV_CONTROL
#include "win32-obj/control_input.h"
#endif
#include "core/read_point.h"  // ReadPointObserver（四个投递口的第二个接收者；C2a）

namespace lift {
namespace input {

// Win32 输入消息 / 鼠标键位（**唯一一份**；present_sdl 与注入脚本共用，⛔ 不要各自再定义）
constexpr std::uint32_t kWmKeyDown = 0x0100u;
constexpr std::uint32_t kWmKeyUp = 0x0101u;
constexpr std::uint32_t kWmMouseMove = 0x0200u;
constexpr std::uint32_t kWmLButtonDown = 0x0201u;
constexpr std::uint32_t kWmLButtonUp = 0x0202u;
constexpr std::uint32_t kWmRButtonDown = 0x0204u;
constexpr std::uint32_t kWmRButtonUp = 0x0205u;
constexpr std::uint32_t kWmMButtonDown = 0x0207u;
constexpr std::uint32_t kWmMButtonUp = 0x0208u;
constexpr std::uint32_t kWmMouseWheel = 0x020Au;
// ★ MK_* 位随按钮映射下沉到 `runtime/input_device.h`（S1）；这里保留同名拼写，调用点不变。
constexpr std::uint32_t kMkLButton = ::lift::kMkLButton;
constexpr std::uint32_t kMkRButton = ::lift::kMkRButton;
constexpr std::uint32_t kMkMButton = ::lift::kMkMButton;

// 按钮 ↔ VK / MK_* 位 / WM_* 消息（**唯一一份**映射：唯一定义在 `runtime/input_device.{h,cpp}`）。
// ★ S1：这两个同名函数只是**转发**（状态层不再反向依赖施加层；调用点不变）。
std::uint32_t vkForMouseButton(MouseButton b);
std::uint32_t flagForMouseButton(MouseButton b);
std::uint32_t messageForMouseButton(MouseButton b, bool down);

// 应用一次输入。`client_x/client_y` 是 guest 客户区坐标；`time_ms` 进 `MSG.time`。
// 返回 false = 这次输入被**租约 / 来源规则拒绝**（§3.2 的 rejected 行）——调用方据此决定
// 要不要打日志；状态与队列都**没有**被改动。
// ★ S4：`accepted==true && change==None`（§3.2 #7/#8/#9/#13/#14/#16）⇒ 返回 true 但**不发消息**。
// ★ `repeat` = Win32 键盘 auto-repeat（§3.11）：`down && repeat` 时即使电平不变也 post 一条
//   `WM_KEYDOWN`（lParam bit30=1，§3.2 #23）。缺省 false（注入侧不建模 repeat）。
bool mouseMove(WindowManager& wm, int client_x, int client_y, InputSource src, std::uint32_t time_ms);
bool mouseButton(WindowManager& wm, int client_x, int client_y, MouseButton b, bool down, InputSource src,
                 std::uint32_t time_ms);
bool mouseWheel(WindowManager& wm, int client_x, int client_y, int delta_120, InputSource src,
                std::uint32_t time_ms);
bool key(WindowManager& wm, std::uint32_t vk, bool down, std::uint32_t scancode, InputSource src,
         std::uint32_t time_ms, bool repeat = false);

// =====================================================================================
// 状态收口（S4 / §3.4 第 6–7 条）：设备只返回待投影的 `LevelRef`，这两个函数**逐条 post up**
//   （`wParam` / `lParam` 从设备**写后回读**）。
//   · `releaseProgram`：清 `O==Program` 的电平，lease 交还 Os（#19）；会话结束 / `releaseAll` 用。
//   · `dropOsLevels`：清 `O==Os` 的电平，Program 的 hold 保留（#20）；失焦 / 暂停恢复用。
//   ⛔ 设备不 post、不持队列 —— 所以投影只能在这里（调用方持有 `WindowManager&`）。
// =====================================================================================
std::vector<LevelRef> releaseProgram(WindowManager& wm, std::uint32_t time_ms);
std::vector<LevelRef> dropOsLevels(WindowManager& wm, std::uint32_t time_ms);

// =====================================================================================
// 投递层入口（S1：**四个**，每个读点第一句调其中一个）
//
// ★ 为什么是四个而不是一个：投递语义按真机分四类（复审确认原设计"按真机分开"是对的）——
//   · **电平**（`GetAsyncKeyState` / `GetCursorPos` / `TranslateMessage` 的修饰键）：读时按当前
//     状态求值 ⇒ `deliverLevel`
//   · **队列**（`PeekMessageA` / `GetMessageA` / `MsgWaitForMultipleObjects` / `WaitMessage` /
//     `GetQueueStatus` / `DispatchMessageA` 的消费端）：push 进 `WindowManager` 的 FIFO ⇒
//     `deliverQueue`
//   · **写点**（`SetCursorPos`）：所有权 / 不被计划顶掉 ⇒ `deliverWrite`
//   · **事件源**（`ReadFile`）：⛔ 它不是输入族，只是"文件读完"的事件源 ⇒ `deliverFileRead`
//   ⇒ 四类都要在**同一次读点内、读之前**落地（flush-before-read 的**位置**在 S1 就留好；
//      S2 才填内容）。
//
// ★ 成本（S1 的硬要求）：**没有控制层输入时 = 一条 null 检查**。这四个函数都是 `inline`：
//   `wm.controlInput()` 是 `host_window.h` 里的 inline 裸指针读，非空才 call `atPoint()`。
//   ⛔ 不要在快路径上取时钟 / 碰容器。
//   ★ C2a（父级裁决 `c2-decisions.md` D-C2-1）：每个口在计划调用**之后**多一次
//     **读点观察者**的判空（`wm.readPointObserver()` 同样是 inline 裸读）。⇒ 缺省档（没有观察者）
//     的代价是**第二条 null 检查**，输出 / 行为逐字节不变。⛔ 不要把它做成回调容器 / 列表：
//     那是"每个读点遍历一次"，也是第二份状态。
//
// ★ 唯一性能口径：判据是**调用点不在执行循环里**（不是"每次多少钱"）。
//
// ★ **线程门（2026-11-27 用户裁决）**：这四个口只服务 **owner 线程（主线程）** 的 guest 输入读点。
//   音频 feeder 跑 guest 解码器时会经 `ReadFile` 进来（`deliverFileRead`），那**不是**输入读点
//   ⇒ 非 owner 线程**直接早退**：⛔ 不许把插件触发路径（`ReadPointObserver`）或控制队列
//   （`ControlInput::atPoint`）带到子线程上去碰 `WindowManager`（`std::map` 并发读 = UB）。
//   判据只用 `wm.onOwnerThread()`（只读，不计数、不打印）；真正的越线程误用仍由
//   `WindowManager::checkMainThread` 抓（`--assert-guest-token` 判红）。
// =====================================================================================
// ★ 控制层输入队列（`ControlInput::atPoint`）是 **dev control 面**：OFF 档 `control_input.cpp`
//   不进 target ⇒ 这里必须整段不编，否则每个读点都会产生一个 Control 符号引用（链接不过）。
//   `WindowManager::controlInput()` 在 OFF 档恒 `nullptr`（没人 `setControlInput`）。
inline void deliverControlPoint(WindowManager& wm, InputPoint point) {
#if LIFT_DEV_CONTROL
    ControlInput* input = wm.controlInput();
    if (input != nullptr) input->atPoint(wm, point);
#else
    (void)wm;
    (void)point;
#endif
}
inline void deliverLevel(WindowManager& wm, InputPoint point) {
    if (!wm.onOwnerThread()) return;
    deliverControlPoint(wm, point);
    if (ReadPointObserver* observer = wm.readPointObserver()) observer->onReadPoint(wm, point);
}
inline void deliverQueue(WindowManager& wm, InputPoint point) {
    if (!wm.onOwnerThread()) return;
    deliverControlPoint(wm, point);
    if (ReadPointObserver* observer = wm.readPointObserver()) observer->onReadPoint(wm, point);
}
inline void deliverWrite(WindowManager& wm, InputPoint point) {
    if (!wm.onOwnerThread()) return;
    deliverControlPoint(wm, point);
    if (ReadPointObserver* observer = wm.readPointObserver()) observer->onReadPoint(wm, point);
}
inline void deliverFileRead(WindowManager& wm, InputPoint point) {
    if (!wm.onOwnerThread()) return;
    deliverControlPoint(wm, point);
    if (ReadPointObserver* observer = wm.readPointObserver()) observer->onReadPoint(wm, point);
}

}  // namespace input
}  // namespace lift
