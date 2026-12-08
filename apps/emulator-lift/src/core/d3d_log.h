// emulator-lift · D3D9 / D3DX9 逐调用日志的**编译期**开关（`LIFT_D3D9_LOG`）
//
// ★ 口径（用户 2026-12-09 裁决）：逐调用日志**默认不编译**。
//   · OFF（默认）= 每个调用点变成 `((void)sizeof(discard(...)))`：**调用消失、实参不求值**，
//     编译器据空语句做优化；实参仍算"被使用"（`/W4 /WX` 下不会变成 unused）。
//   · ON  = 用 `-DLIFT_D3D9_LOG=ON` 重配 + 重建；**还要** `--log-level debug` 才看得见
//     （helper 的级别仍是 `Debug` —— 编译期开关只决定"有没有这些行"，不改变运行时可见性口径）。
// ★ ⛔ 只包逐调用 `*Log` helper：`*Warn` / `*Trap` / 一次性 readout / `LogGeneral` **不在门内**
//   （默认 `warn` 档必须看得见告警与停机现场）。
// ★ 为什么是**宏**而不是 `if constexpr` / 函数体早退：只有调用点整体消失，实参（`.c_str()` /
//   `rdFloat` / 8 次 guest 读）才不被求值，格式串与调用才真正离开二进制。
#pragma once

// ★ 直接编 .cpp（不经 CMake 的夹具）时的缺省：**OFF** —— 与"默认不编译逐调用日志"一致。
#ifndef LIFT_D3D9_LOG
#define LIFT_D3D9_LOG 0
#endif

namespace lift::d3d_log_detail {
// 只用于 `sizeof` 的**不求值**丢弃：OFF 档的实参不被求值，同时仍算"被使用"
// （变量 / 形参不会变成 unused ⇒ 不需要 `#pragma warning` 掩盖）。
// ⛔ 只声明、不定义：`sizeof` 的操作数是不求值语境，它永远不会被真正调用。
template <typename... Args>
char discard(Args&&...);
}  // namespace lift::d3d_log_detail

#if LIFT_D3D9_LOG
#define LIFT_D3D9_LOG_ON 1
#else
#define LIFT_D3D9_LOG_ON 0
#endif
