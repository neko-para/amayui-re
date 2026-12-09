// emulator-lift · 测试专用的 `LiftFn` 调用适配器（pure 档；只给 tests/*.cpp 用，⛔ 不进产品）
//
// ★ 为什么需要它（P1a，2026-12-09）：`lift::LiftFn` 的 ABI 已去掉 `%st` 参数 ——
//   生成物入口是 `fn(cpu, mem, ea)`，`%st` 由入口自己 `getelementptr i8, ptr %cpu, i64 0` 派生。
//   而差分测试的**活状态**是一个 `LiftRegs` 镜像（它与解释器臂共享、跨多次 `fn` 调用保活，
//   断言也逐字段读它）。⇒ 每次调用前后各做一次搬运，把"测试账本"与 `cpu.r[]` 对齐。
//
// ★ 这**不是**产品路径：产品（`aot_run` / `aot_winmm` / `aot_feeder`）直接传 `&cpu`，
//   执行期间寄存器写就落在 `cpu.r[]` 上，没有镜像、没有搬运。P1b 起 helper 也只收 `cpu`
//   （寄存器现场就是 `cpu.r[]`）⇒ `LiftRegs` / 搬运函数在 product 侧只剩"装配前的初始现场"，
//   ⛔ 不要把它当成第二份状态。
//
// ★ 用法：把 `f(&regs, mem, ea, &cpu)` 换成 `lift_test::callLifted(f, regs, mem, ea, cpu)`。
#pragma once

#include <cstdint>

#include "aot/lift_abi.h"
#include "core/x86.h"

namespace lift_test {

// 测试镜像（`regs`）→ `cpu.r[]`；调 `fn(&cpu, mem, ea)`；再 `cpu.r[]` → 测试镜像。
// 返回 = `fn` 的返回值（下一个 guest EA / 哨兵）。
inline std::uint32_t callLifted(lift::LiftFn fn, LiftRegs& regs, std::uint8_t* mem,
                                std::uint32_t ea, lift::X86& cpu) {
    lift::liftRegsToCpu(regs, cpu);
    const std::uint32_t next = fn(&cpu, mem, ea);
    lift::liftCpuToRegs(cpu, regs);
    return next;
}

}  // namespace lift_test
