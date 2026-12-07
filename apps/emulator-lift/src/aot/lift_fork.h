// emulator-lift · AOT · fork 宿主 shim 的 C 接口（`aot/fork.txt` 的 `shim=` 名字必须在这里有定义）
//
// ★ 签名固定为 `(void* st, std::uint8_t* mem, std::uint32_t block_ea) -> i32`：
//   IR 侧是 `call i32 @<shim>(ptr %st, ptr %mem, i32 <块首 EA>)`（`lift_gen_emit.cpp` 的
//   `GenBlock::replace_shim` 分支）。返回值**被 IR 忽略** —— 后继由原块尾决定。
// ★ `st` / `mem` 是**宿主指针**（`liftRegsView(cpu)` / `GuestMemory::host(0)`），不是 guest EA。
#pragma once

#include <cstdint>

extern "C" {

// P1 原型：只记一行 / 计数，不改 guest 状态。见 `lift_fork.cpp` 的头注。
std::uint32_t lift_fork_probe(void* st, std::uint8_t* mem, std::uint32_t block_ea);

// 诊断读数：本进程里 `lift_fork_probe` 被调用过几次（⛔ 不参与默认档输出）。
std::uint64_t lift_fork_probe_hits();

}  // extern "C"
