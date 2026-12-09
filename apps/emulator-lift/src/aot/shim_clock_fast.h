// emulator-lift · M2′：`timeGetTime` 的**trampoline 内**快路径（shim 分支专用）
//
// ★ 为什么需要它（B2′ 的覆盖面缺口）：
//   B2′（`call [IAT 槽]` → `@lift_shim_import`）只认**纯绝对 disp** 的 `call`。REIGN 卡顿帧的热站点是
//   `.text:00412408 mov ebx, timeGetTime` + `.text:00412496 call ebx` —— **寄存器间接**，B2′ 结构上
//   覆盖不到 ⇒ 那 95.4 万次 `timeGetTime` 仍走 `lift_dyn` → trampoline → `lift_shim_id`。
//   M2′ 把"**怎么执行 shim**"换成宿主直算，但**不换"执行完做什么"**：
//     · 判据 / 执行在本头 + `lift_abi.cpp`；
//     · **shim 后置段一行不动** —— 仍在 `aot_run.cpp` 的同一条分支里（`logPresentedFrames` /
//       `!cpu_.running` 归类 / `kLiftHalt` / `ea = next` / `--max-frames` / `continue`）。
//   ⇒ 这是 design §1.5 那张表里**唯一**允许离开 `invokePrepared` 的部分（`timeGetTime` 的语义 =
//   "读宿主 Clock + 写 EAX / 弹 4 字节 / 置 EIP"），定时器 / 帧读数 / 停机闸门全都照旧。
//
// ★ 与"B2′ 直呼"的关系：B2′ 只做"返回桩 EA / 槽值"，**不执行 shim**（2026-11-29 收窄，复审 S1-1）；
//   所以 `timeGetTime` 全内联的**唯一**落点就是本头 + `lift_abi.cpp` 的 `liftClockMsShimFast`。
//   ⛔ 不要再把它加回 `lift_shim_import`：P1b 起那个入口只收 `cpu`，寄存器现场就是 `cpu.r[]`；
//      把它当 `LiftRegs&` 解引用仍然是严格别名 UB（`lift_abi.h` 的 `liftRegsView` 注记）。
//
// ★ direct-clock（2026-11-30）：`lift_clock_ms_direct` **复用本头的判据与叶子**（同一
//   `clockMsShimFastAllowed` + 同一 `liftClockMsShimFast`，⛔ 不写第二套时钟语义）。生成期
//   （`lift-gen`）也读 `runtime/shim_fast.h` 的 `fastShimFor`，但那只是**名字 → `ClockMs`** 的
//   站点筛选（决定发不发 `@lift_clock_ms_direct`），⛔ 不做注册、不做执行、不判定运行期条件。
#pragma once

#include <cstdint>

#include "core/shims.h"  // ShimDef / FastShim（唯一一份"允许全内联"的名单）
#include "core/x86.h"    // X86（cpu.clock 判据 / EAX / ESP / EIP）

namespace lift {

// ★ M2′ 的**唯一判据**（`aot_run.cpp` 的 shim 分支与 CTest 共用；⛔ 不要在两处各写一份）。
//   五个前提缺一 ⇒ 回退 `lift_shim_id`（今天的形状）：
//   ① `def != nullptr`（桩 EA 已经解析出登记项）；
//   ② `def->fast == ClockMs`（登记期硬检查已钉住 stdcall / 0 参 / 有实现）；
//   ③ `cpu.clock != nullptr` —— 缺了就走原路，由 `shimTimeGetTime` 的 `requireClock` 报**同一条**
//      诊断（⛔ 不在这里复制那句字符串）；
//   ④ `!trace_on` —— `--shim-trace` 是**可判面**（`[aot-shim] …` 行），快路径不建 `ShimCall`、
//      不拿 `def` 的名字，所以开 trace 时一律走原路（trace 行不能丢）；
//   ⑤ `!no_clock_fast` —— `--no-shim-clock-fast`（同一二进制 A/B，IR 不变）。
inline bool clockMsShimFastAllowed(const X86& cpu, const ShimDef* def, bool trace_on,
                                   bool no_clock_fast) {
    return def != nullptr && def->fast == FastShim::ClockMs && cpu.clock != nullptr && !trace_on &&
           !no_clock_fast;
}

// 执行一个 ClockMs shim（**等价于** `invokePrepared` 对 `timeGetTime` 的全部可见效果）：
//   `called` / `call_count` 记账（`atomic_ref`，与 `prepareLocked` 同一口径）
//   → 读 `[esp]`（返回地址）→ `EAX = Clock::nowMs()`
//   → `ESP += 4`（stdcall 0 参）→ `EIP = 返回地址` → 返回返回地址（= 派发循环里的 `next`）。
// ⛔ 不写任何 guest 内存（`timeGetTime` 没有出参）；⛔ 不建 `ShimCall`。
// ⛔ 不写 EFLAGS / 其余 6 个 GPR / x87 / SSE（`shimTimeGetTime` 只写 `call.result`）。
// ★ **不取 `GuestToken`**（2026-12-09 用户裁决：「获取时间本来就不需要 token」）：本叶子只读
//   `Clock`（`nowMs()` 的暂停三字段由 `seq_` 的 seqlock 包成一致快照 ⇒ 读者可与 freeze/unfreeze
//   并发，winmm 第二执行流本来就这么读）与本执行流自己的 `[esp]`；**不碰** guest 可见共享容器、
//   不跑观察者 / 消息队列 ⇒ 不在 `GuestToken` 的临界区里。
//   令牌仍是 `invokePrepared` / `liftPeekShimFast` 的不变式（那两条路径真会碰容器 / 观察者）。
std::uint32_t liftClockMsShimFast(X86& cpu, const ShimDef& def);

}  // namespace lift
