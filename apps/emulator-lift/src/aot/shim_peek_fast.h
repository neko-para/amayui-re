// emulator-lift · PeekDirect（`PeekMessageA`）**direct 直呼**的判据 + 执行叶子
//
// ★ 现行为（2026-12-10 起）：本头的判据与叶子**只服务** `lift_peek_direct`（生成期在
//   `PeekMessageA` 的**绝对 IAT 槽**站点发 `@lift_peek_direct`）。trampoline 的 shim 分支里的
//   M4 快叶子**已删除**：`aot_run.cpp` 对所有桩 EA 一律 `lift_shim_id`。⇒ 这里只回答
//   "direct 命中后能不能直呼 `def.fn`"。
//
// ★ 历史（2026-11-30，读数出处）：REIGN SAVE17 的 1604 帧里 `PeekMessageA` 被调 318,068 次 /
//   105.1 ms（`docs/03-emulator/perf-reign-move.md:100`）。热站点是**纯绝对** `call [IAT 槽]`
//   （`0x41237D`，`lst:29236`）⇒ 生成期能直呼，省掉 trampoline 与 `invokeById` 的那两段框架税，
//   **保留同一个 shim 体**（消息队列 / 过滤 / `WM_QUIT` / 控制层 / 观察者全由它处理）。
//
// ★ 判据（唯一一份；`lift_peek_direct` 与 CTest 共用）：
//     前置条件 `def != nullptr` —— `importGate` 命中已蕴含（`lift_abi.cpp` 的 gate）。
//     def->fn != nullptr            —— **防御性**：`bind()` 已把 `fn == nullptr` 的 fast 降级成
//                                      `None`；少了它，万一将来有人直写 `fast`，这里会调空指针而不是
//                                      走 stub ⇒ trap 的原路。
//     def->fast == PeekDirect       —— 只有 `user32!PeekMessageA` 会被 `fastShimFor` 分类成它；
//                                      `bind()` 的登记期检查已钉住 stdcall / 5 参 / `fn != nullptr`
//                                      （不成立 ⇒ 降级 `None` + warn ⇒ 这里自然拒绝）。
//     trace（仅 `LIFT_INSTRUMENT` 档）—— `[aot-shim]` 行在派发循环里打；direct 不进那条分支
//                                      ⇒ 开 trace 回退。产品档整段编译期消失。
//     !watchOn()                    —— `LIFT_WATCH` 的写命中行靠 `invokePrepared` 的
//                                      `WatchShimNameScope` 带 shim 名；direct 不建那个 scope
//                                      ⇒ 开档时一律回慢路，⛔ 不让诊断读数静默失去归属。
//                                      ★ 编译期档位：`LIFT_WATCH_BUILD=OFF`（产品 / 体验档缺省）
//                                      ⇒ `watchOn()` 是 `constexpr false`，`!watchOn()` 恒 true
//                                      ⇒ 这一项**编译期消失**（不是运行期 bool）。
//   ★ `cpu.windows != nullptr` **不再是判据**：它是 ABI 前置条件（`lift_abi.h` 文件头；
//     `lift_peek_direct` 入口的 `assert(cpu.windows != nullptr || !cpu.guest_thread_is_main)`）。
//     主线程上下文由 `AotHost::init` / `BareFixture` 无条件装配；winmm 第二上下文**故意**
//     `windows = nullptr`（`winmm_context.cpp`），它的 UI 入口由 `hostThreadGate` 在 shim 体内先拦
//     （`host_thread_gate.h`）。⛔ 不要为让断言成立给 winmm 接 WindowManager。
//
// ★ 等价性（`invokePrepared` 对 Peek 的全部可见效果，逐项）：
//     `ret_ea = mem.rd32(esp)` · `ShimCall`（cpu/conv/argc/ret_ea/def/stdcall_bytes）·
//     `GuestToken::Guard` + `check("shim.invoke")`（⛔ **不豁免**；318k 次 × ~15 ns 可接受，
//     别为它冒语义风险）· `def.fn(cpu, call)` · `EAX = call.result` ·
//     `take_control` 短路 · `ESP += 4 + stdcall_bytes` · `EIP = ret_ea` ·
//     `called` / `call_count` 经 `shimNoteCall()` 补上（`invokeById` 的那一笔在快路径上不发生）。
//   ⚠ 不累计 `ShimDef::ns`（计时仍由 `aot_run.cpp` 的 `shim_ms` 采样包住），也不打 `[shim]` 行。
//   ★ **`running` 的兜底不在这里**：trampoline 在调用之后查 `!cpu_.running`；`lift_peek_direct`
//     没有那段后置段 ⇒ **它自己**必须 `return cpu.running ? ret : kLiftHalt`
//     （`lift_abi.cpp` 的 helper 末行 / 设计 §4.2）。
//
// ★ 为什么可以**不拿** shims 锁：`def` 指向 `defs_`（`std::deque`，引用稳定）里已存在的元素，
//   `fn/conv/argc/stub_ea/fast` 登记后不再改写；`called` / `call_count` 走 `atomic_ref`
//   （`shims.h:143-147`）。与 M1/M2′ 同一条论证。
#pragma once

#include <cassert>
#include <cstdint>

#include "core/lift_instrument.h"  // `lift::kInstrument`（trace 检查的编译期门）
#include "core/memory.h"  // watchOn()（`LIFT_WATCH` 下 shim 名归属要回慢路）
#include "core/shims.h"   // ShimDef / FastShim
#include "core/x86.h"     // X86（叶子驱动真 X86；EAX / ESP / EIP）

namespace lift {

inline bool peekShimFastAllowed(const ShimDef* def, bool trace_on) {
    assert(def != nullptr);  // 前置条件：`importGate` 命中的 `gate.def`
    // ★ `def->fn != nullptr` 是**防御性**的（`bind()` 已把 fn==nullptr 的 fast 降级成 None）；
    //   少了它，万一将来有人直写 `fast`，这里会调空指针而不是走 stub ⇒ trap 的原路。
    // ★ `!watchOn()`：`LIFT_WATCH` 的写命中行靠 `invokePrepared` 的 `WatchShimNameScope` 带 shim 名；
    //   快路径不建那个 scope ⇒ 开档时一律回慢路，⛔ 不让诊断读数静默失去归属。
    //   OFF 档 `watchOn()` 恒 false ⇒ 这一项常量 true、整段编译期消失（见 `core/memory.h`）。
    // ★ trace 只在仪器档存在（`if constexpr`）：产品档整段编译期消失。
    if constexpr (lift::kInstrument) {
        if (trace_on) return false;
    }
    return def->fn != nullptr && def->fast == FastShim::PeekDirect && !watchOn();
}

// 执行一个 PeekDirect shim（**等价于** `invokePrepared` 对 `PeekMessageA` 的全部可见效果）：
//   记账（`shimNoteCall`）→ 读 `[esp]` → 取 `GuestToken` + `check("shim.invoke")` → `def.fn(cpu, call)`
//   → `EAX = call.result` → `take_control` 短路 → `ESP += 4 + stdcall_bytes` → `EIP = ret_ea`
//   → 返回返回地址（= 派发循环里的 `next`）。
// ⛔ 不复制 shim 体（消息队列 / 过滤 / `WM_QUIT` / 控制层 / 观察者全在 `shimPeekMessageA` 里）。
// ⛔ 不写 EFLAGS / 其余 6 个 GPR / x87 / SSE（`shimPeekMessageA` 只写 `call.result` 与 msg 缓冲）。
std::uint32_t liftPeekShimFast(X86& cpu, const ShimDef& def);

}  // namespace lift
