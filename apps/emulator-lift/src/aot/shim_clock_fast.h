// emulator-lift · ClockMs（`timeGetTime`）**direct 直呼**的判据 + 执行叶子
//
// ★ 现行为（2026-12-10 起）：本头的判据与叶子**只服务** `lift_clock_ms_direct`（生成期在
//   `def->fast == ClockMs` 的寄存器来源站点发 `@lift_clock_ms_direct`）。trampoline 的 shim 分支
//   里的 M2′ 快叶子**已删除**：`aot_run.cpp` 对所有桩 EA 一律 `lift_shim_id`（没有直呼的站点走
//   完整慢路）。⇒ 这里只回答"direct 命中后能不能执行叶子"，不再有 trampoline 侧的选择。
//
// ★ 为什么有这个 direct 档（B2′ 的覆盖面缺口，2026-11 的取证）：B2′（`call [IAT 槽]` →
//   `@lift_shim_import`）只认**纯绝对 disp** 的 `call`。REIGN 卡顿帧的热站点是
//   `.text:00412408 mov ebx, timeGetTime` + `.text:00412496 call ebx` —— **寄存器间接**，B2′
//   结构上覆盖不到。生成期 A 分析能把"寄存器值来自 IAT 槽"的站点再分一档；命中且能快时
//   **执行既有叶子**，否则返回 `stub_ea` 交回 trampoline（诊断 / 后置段一行不丢）。
//
// ★ ⛔ 不写第二套时钟语义：`nowMs()` / `shimNoteCall` / EAX/ESP/EIP 的写法全在
//   `liftClockMsShimFast`（`lift_abi.cpp`，唯一一份）。生成期（`lift-gen`）也读
//   `core/shim_fast.h` 的 `fastShimFor`，但那只是**名字 → `ClockMs`** 的站点筛选
//   （决定发不发 `@lift_clock_ms_direct`），⛔ 不做注册、不做执行、不判定运行期条件。
#pragma once

#include <cassert>
#include <cstdint>

#include "core/lift_instrument.h"  // `lift::kInstrument`（trace 检查的编译期门）
#include "core/shims.h"  // ShimDef / FastShim（唯一一份"允许全内联"的名单）
#include "core/x86.h"    // X86（叶子驱动真 X86；EAX / ESP / EIP）

namespace lift {

// ★ direct 的**唯一判据**（`lift_clock_ms_direct` 与 CTest 共用；⛔ 不要在两处各写一份）。
//   前置条件：`def != nullptr` —— `importGate` 命中已蕴含（`lift_abi.cpp` 的 gate）。
//   ① `def->fast == ClockMs` —— **登记降级防线**：`bind()` 对不成立者降级 `None` + 一次 warn
//      （**不 abort**，`shims.cpp`）⇒ 少了这一条，一个"fn 为空 / 形状不符"的 `winmm!timeGetTime`
//      会被静默实现成可用时钟（guest 可见语义变化：该 trap 的导入没 trap）。⛔ 不要为省一格
//      load 删掉它。
//   ② trace：只在 `LIFT_INSTRUMENT` 档存在（`if constexpr`）—— trace 是 `[aot-shim]` 的可判面，
//      而 `[aot-shim]` 只在 trampoline 的 shim 分支打；direct 不经过那里 ⇒ trace 开时返回 stub，
//      让 trampoline 照打。产品档（OFF）整段编译期消失。
//   ★ `cpu.clock != nullptr` **不再是判据**：它是 ABI 前置条件（`lift_abi.h` 文件头；
//     `lift_clock_ms_direct` 入口的 `assert`），生产装配（`AotHost::init` / `BareFixture`）恒非空。
inline bool clockMsShimFastAllowed(const ShimDef* def, bool trace_on) {
    assert(def != nullptr);  // 前置条件：`importGate` 命中的 `gate.def`
    if constexpr (lift::kInstrument) {
        if (trace_on) return false;
    }
    return def->fast == FastShim::ClockMs;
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
