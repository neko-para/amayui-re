// emulator-lift · `LIFT_INSTRUMENT` 的 C++ 面（**唯一**的编译期开关判据）
//
// ★ 口径（设计 `.tmp/lift-eff/shim-boundary-design.md` §3）：
//   · ON  = dev / 验收档（三个 preset 显式 `-DLIFT_INSTRUMENT=ON`）
//   · OFF = 产品 / 体验档；**缺省就是这一档** ⇒ 每派发 / 每 shim 的仪器**编译期消失**
// ★ 门的写法统一 `if constexpr (lift::kInstrument)`（不是 `#if`）：被门住的块里仍有必须在
//   两种档下**编译**的声明（`def_id` / `shim_id1` / `next` 的求值顺序），`if constexpr` 与
//   `#if` 等价地让整块消失，但不会切碎作用域。
// ★ `lift_tick`（`insns`）/ `ShimDef::called` / `g_importFallback` / `g_clockDirectSlow` 是
//   **不能关**的三类（缺口清单 / 冷路径信号 / 停机真源）—— 见设计 §3.3。
#pragma once

// ★ 直接编 .cpp（不经 CMake 的夹具）时的缺省：**OFF**（与产品 / 体验档一致）；
//   CMake 显式传的 `LIFT_INSTRUMENT=ON/OFF` 优先（目录级 `add_compile_definitions`）。
//   ⛔ 不要反过来缺省 ON —— 那会让"忘了传宏"的构建静默背上每派发 / 每 shim 仪器。
#ifndef LIFT_INSTRUMENT
#  define LIFT_INSTRUMENT 0
#endif

namespace lift {

inline constexpr bool kInstrument = (LIFT_INSTRUMENT != 0);

}  // namespace lift
