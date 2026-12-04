// emulator-lift · 操作码分类的**声明**（S1a：`op_class` 从 `exec.cpp` 拆出后的头）
//
// ★ 为什么单独一个头：`opIsControl` / `opIsX87` / `opImplemented` 同时被**构建期**
//   （`lift_gen*` / `closure_build.cpp`）、`decode.cpp` 与产品使用。它们原先声明在
//   `runtime/exec.h` —— 那个头与 `exec.cpp`（解释器调度器）同名，读者会以为"用这几个纯函数
//   就得链 `exec.cpp`"。现在声明在这里；`runtime/exec.h` 仍包含它（旧 include 不必改）。
// ★ `opName` 的声明一直在 `runtime/insn.h`（与 `Op` 同头），这里不重复。
#pragma once

#include "runtime/insn.h"

namespace lift {

// 控制流指令（块在这里收尾）
bool opIsControl(Op op);
// x87 家族（`Op::Fld .. Op::F2xm1` 的连续区间）
bool opIsX87(Op op);
// 是否已实现（`Op::Other` 与 M1b 的族返回 false）
bool opImplemented(Op op);

}  // namespace lift
