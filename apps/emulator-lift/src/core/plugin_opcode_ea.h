// emulator-lift · 插件私有脚本 opcode **`0x3F2`** 的**一次性安装点 EA**（唯一一份；生成器与插件层共用）
//
// ★ 为什么不复用 `core/aot_hook_ea.h` 的 `kHostHookEas`：那组常量的语义是"**必须留在派发边界**上的
//   宿主语义钩子"（skip-logo / recovery：每次派发经过它们时做一次 guest 状态判定）。本文件的 EA 是
//   **构建期**决定的**块入口注入点**：`lift-gen` 在 `0x4BB412` 的块入口发**一条**
//   `call void @lift_plugin_opcode_init(ptr %cpu)`，整个 run 只执行一次。
//   ⇒ 两者都不是"按 EA 开特判语义"，但判据完全不同（一个是每次派发可见，一个是块入口只一次），
//     混进同一张表会让"钩子必须在派发边界"这条不变量出现第二份含义。
//
// ★ 位置依据（`.lst`，只读锚；⛔ 不从语料行号推）：
//   · `0x4BB40D` = `call sub_417800` —— 本 PE 里**唯一**的重填调用点。`sub_417800` 按 CreateObject
//     掩码把 `Engine+0xA509C` 的 1024 项 handler 表**整张重填**（`0x417965..0x4179D0` 每轮写 4 项
//     `sub_418E30`，`ecx=esi+0A30D8`，`add ecx,10h` × `0x100`）。
//   · `0x4BB412` = 该 call 的 **resume EA**（`0x4BB40D + 5`）。生成器把每条静态 call 的下一条 EA
//     加进入口集 ⇒ 它在派发表里（`lift_table.inc` 有 `LIFT_AOT_ENTRY(0x004BB412u, …)`），
//     也是本注入点：**重填之后、VM 循环（`0x4BB517 call sub_412290`）之前**。
//   · `0x417800` = 重填函数本身（`--closure-gate` 硬闸要核这个静态 call 目标）。
//   · `0x418E30` = handler 表的**默认 handler**（构造器 `sub_415640` 用 `rep stosd` 打的底）。
//     `0x3F2` 那一格不在构造器随后 544 条逐槽覆写里 ⇒ 装前它应当就是 `0x418E30`
//     （运行期 trace 行的 `old=` 就是这条证据；⛔ 不是断言，PE 一变 pin 先拦）。
//
// ★ 为什么必须"重填之后"：`0x4BAA3A` 才发布 Engine 单例（`core/engine_marker.h`），而
//   `0x4BAA3A` < `0x4BB40D` < `0x4BB412` ⇒ **在 `0x4BAA3A` 之后、`0x4BB40D` 之前**装 =
//   被这次重填整张覆盖 ⇒ 0x3F2 落默认 handler ⇒ HUD 文字静默消失。
//   这也是旧实现"每块边界 `rd32` 一次、被重填就重写"的**唯一**原因。
#pragma once

#include <cstdint>

namespace lift {
namespace aot {

// `call sub_417800` 的站点 EA（`0x4BB40D`；5 字节 `call rel32`）。
constexpr std::uint32_t kPluginOpcodeResetCallEa = 0x004BB40Du;
// 上面那条 call 的 resume EA = 生成器注入 `lift_plugin_opcode_init` 的块入口（`0x4BB412`）。
constexpr std::uint32_t kPluginOpcodeInitEa = 0x004BB412u;
// 重填函数（静态 call 目标；`--closure-gate` 硬闸核对它，⛔ 换 PE 前先改这里）。
constexpr std::uint32_t kPluginOpcodeResetTargetEa = 0x00417800u;
// handler 表的默认 handler（构造器打底值；trace 行 `old=` 的对照）。
constexpr std::uint32_t kPluginOpcodeDefaultHandlerEa = 0x00418E30u;

}  // namespace aot
}  // namespace lift
