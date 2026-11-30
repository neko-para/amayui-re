// emulator-lift · M4：`PeekMessageA` 的**trampoline 内**快路径（shim 分支专用）
//
// ★ 为什么需要它（读数出处）：REIGN SAVE17 的 1604 帧里 `PeekMessageA` 被调 318,068 次 /
//   105.1 ms（`docs/03-emulator/perf-reign-move.md:100`）。热站点是**纯绝对** `call [IAT 槽]`
//   （`0x41237D`，`lst:29236`）⇒ B2′ 的 `@lift_shim_import` 能认出来；但认出之后仍要返回桩 EA、
//   回 trampoline、`lift_shim_id` → `invokeById`（shims 锁 + `prepareLocked` 的 48 B POD）→
//   `invokePrepared`（另建一次 `ShimCallDef` / `ShimCall` + 取令牌）→ 才执行 `shimPeekMessageA`。
//   M4 把"**怎么执行 shim**"换成直呼：跳过 trampoline 与 `invokeById` 的那两段框架税，
//   **保留同一个 shim 体**（消息队列 / 过滤 / `WM_QUIT` / 控制层 / 观察者全由它处理）。
//
// ★ 与 M2′（`shim_clock_fast.h`）的关系：
//   · `ClockMs` 的叶子**自己算完**（`timeGetTime` 只有"读时钟 + 写 EAX"）；
//   · `PeekDirect` 的叶子**直呼 `def.fn`**（消息队列语义只有一份实现，⛔ 不许在这里写第二套判据）。
//   两者的共同点：执行完仍回到 `aot_run.cpp` 的**同一条 shim 后置段**（帧读数 / `!cpu_.running`
//   归类 / `kLiftHalt` / `--max-frames` / `continue`），那一段一行不动。
//
// ★ 判据（唯一一份；`aot_run.cpp` 的 shim 分支、`lift_peek_direct` 与 CTest 共用）：
//     def != nullptr            —— 桩 EA 已解析出登记项
//     def->fast == PeekDirect   —— 只有 `user32!PeekMessageA` 会被 `fastShimFor` 分类成它；
//                                  `bind()` 的登记期检查已钉住 stdcall / 5 参 / `fn != nullptr`
//                                  （不成立 ⇒ 降级 `None` + warn ⇒ 这里自然拒绝）
//     cpu.windows != nullptr    —— `shimPeekMessageA` 直接解引用它；快路径**不替它兜底**
//     !trace_on                —— `[aot-shim]` 行在派发循环里打；快路径不进那条分支 ⇒ 开 trace 回退
//     !no_flag                 —— `--no-shim-peek-fast`（同一二进制 A/B / 回退开关）
//   ★ 两个调用方的 `no_flag` 不同：trampoline 传 `no_shim_peek_fast`；`lift_peek_direct` 传
//     `liftShimDirectOff`（= `--no-shim-direct` 或 `--no-shim-peek-fast` 的合成）。判据本身一格不改。
//
// ★ 等价性（`invokePrepared` 对 Peek 的全部可见效果，逐项）：
//     `ret_ea = mem.rd32(esp)` · `ShimCall`（cpu/conv/argc/ret_ea/def/stdcall_bytes）·
//     `GuestToken::Guard` + `check("shim.invoke")`（⛔ **不豁免**；318k 次 × ~15 ns 可接受，
//     别为它冒语义风险）· `def.fn(cpu, call)` · `EAX = call.result` ·
//     `take_control` 短路 · `ESP += 4 + stdcall_bytes` · `EIP = ret_ea` ·
//     `called` / `call_count` 经 `shimNoteCall()` 补上（`invokeById` 的那一笔在快路径上不发生）。
//   ⚠ 不累计 `ShimDef::ns`（计时仍由 `aot_run.cpp` 的 `shim_ms` 采样包住），也不打 `[shim]` 行。
//   ★ **`running` 的兜底不在这里**（M4 的既有断言依赖 `return ret_ea`）：trampoline 在调用之后
//     紧接着查 `!cpu_.running`；`lift_peek_direct` 没有那段后置段 ⇒ **它自己**必须
//     `return cpu.running ? ret : kLiftHalt`（`lift_abi.cpp` 的 helper 末行 / 设计 §4.2）。
//
// ★ 为什么可以**不拿** shims 锁：`def` 指向 `defs_`（`std::deque`，引用稳定）里已存在的元素，
//   `fn/conv/argc/stub_ea/fast` 登记后不再改写；`called` / `call_count` 走 `atomic_ref`
//   （`shims.h:143-147`）。与 M1/M2′ 同一条论证。
#pragma once

#include <cstdint>

#include "runtime/memory.h"  // watchOn()（`LIFT_WATCH` 下 shim 名归属要回慢路）
#include "runtime/shims.h"   // ShimDef / FastShim
#include "runtime/x86.h"     // X86（windows 判据 / EAX / ESP / EIP）

namespace lift {

inline bool peekShimFastAllowed(const X86& cpu, const ShimDef* def, bool trace_on, bool no_flag) {
    // ★ `def->fn != nullptr` 是**防御性**的（`bind()` 已把 fn==nullptr 的 fast 降级成 None）；
    //   少了它，万一将来有人直写 `fast`，这里会调空指针而不是走 stub ⇒ trap 的原路。
    // ★ `!watchOn()`：`LIFT_WATCH` 的写命中行靠 `invokePrepared` 的 `WatchShimNameScope` 带 shim 名；
    //   快路径不建那个 scope ⇒ 开档时一律回慢路，⛔ 不让诊断读数静默失去归属。
    return def != nullptr && def->fn != nullptr && def->fast == FastShim::PeekDirect &&
           cpu.windows != nullptr && !trace_on && !no_flag && !watchOn();
}

// 执行一个 PeekDirect shim（**等价于** `invokePrepared` 对 `PeekMessageA` 的全部可见效果）：
//   记账（`shimNoteCall`）→ 读 `[esp]` → 取 `GuestToken` + `check("shim.invoke")` → `def.fn(cpu, call)`
//   → `EAX = call.result` → `take_control` 短路 → `ESP += 4 + stdcall_bytes` → `EIP = ret_ea`
//   → 返回返回地址（= 派发循环里的 `next`）。
// ⛔ 不复制 shim 体（消息队列 / 过滤 / `WM_QUIT` / 控制层 / 观察者全在 `shimPeekMessageA` 里）。
// ⛔ 不写 EFLAGS / 其余 6 个 GPR / x87 / SSE（`shimPeekMessageA` 只写 `call.result` 与 msg 缓冲）。
std::uint32_t liftPeekShimFast(X86& cpu, const ShimDef& def);

}  // namespace lift
