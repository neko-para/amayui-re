// emulator-lift · **生成代码契约**：`X86` 里 `insns` 的字节偏移（唯一一份常量）
//
// ★ 为什么要这个文件：`LIFT_S7_RUNTIME_GUARD=ON` 的**周期 checkpoint** 要在生成代码里比较
//   `cpu.insns`（"每 K 条 guest 指令 yield 一次"，K = trampoline 的 `kCheckStride`）。
//   发射器（`src/aot/lift_gen_emit.cpp`）只拿到一个 `ptr %cpu` ⇒ 必须把偏移算成
//   `getelementptr i8, ptr %cpu, i64 <常量>`。
//   ⛔ 这个数字**不许**散落在发射器里（写错 = 静默读错字段，只有真跑才看得出来）。
//
// ★ 判据在 `src/runtime/lift_abi.cpp`：一组 `static_assert(offsetof(lift::X86, insns) == kInsns)`
//   ⇒ 改了 `x86.h` 的字段顺序就**构建期红**（⛔ 不是"跑起来才发现"）。
//
// ★ 为什么是**字面量**而不是 `offsetof` 表达式：与 `runtime/x87_layout.h` 同一条口径 ——
//   发射器是独立 TU，只依赖这份头，不把 `x86.h` 的整条 include 链拖进去；字面量 + 断言 =
//   显式契约，"改了却没同步"会当场红（自动推导会让改动静默通过）。
#pragma once

#include <cstdint>

namespace lift {
namespace cpulayout {

// `offsetof(lift::X86, insns)`：已执行的 guest 指令数（`std::uint64_t`，只由 `lift_tick` 写）。
// ⚠ 生成代码**只读**这一格（周期 checkpoint 的判据），⛔ 不许写。
constexpr std::uint64_t kInsns = 1760;

}  // namespace cpulayout
}  // namespace lift
