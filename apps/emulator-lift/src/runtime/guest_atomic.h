// emulator-lift · guest 原子操作的 C2 运行期硬闸（winmm 设计 v2 §1.7；P3 的 C-3）
//
// ★ 本线**不建模** guest 原子性 / TSO（设计 §1.7 的裁决 (b)）。本文件把"不许静默落进来"
//   做成两条 inline 函数：
//     · `guestAtomicKindOf(in, out)` = **唯一**判据（哪些指令算原子 RMW）；
//     · `guestAtomicGate(cpu, ea, kind, api)` = **唯一**闸（主线程 / 音频 feeder 放行；
//       其它执行流响亮停）。
//
// ★ 为什么是 header-only：`exec_integer.cpp` 在 `emulator-lift-core`，而 `emulator-lift-gen`
//   默认只链 core（设计 §2.5 / R13）⇒ 闸若定义在 runtime 的 `.cpp` 里，构建期工具会在链接期
//   `undefined reference`（而且它是 build-time tool，不在 CTest 覆盖里）。`inline` 也把主线程
//   快路径（两个 bool 读）内联掉。
//
// ★ 判据的唯一性（⛔ 不要在第二个地方再写一遍表）：
//   · 解释器：`exec_integer.cpp` 的 `execInteger` **入口**；
//   · AOT：`lift_gen_emit.cpp` 的 `unsupportedReasonOf` 把命中者 **deopt 到 `lift_one`**
//     （→ `execInsn` → `execInteger` 入口），⛔ 不新增 IR 调用 / 不改 `emitInsn`；
//   · shim：`kernel32_error_tls.cpp` 的 5 个 `Interlocked*` 与 `kernel32_sync.cpp` 的
//     3 个 `Interlocked*EntrySList`（`QueryDepthSList` 只读，不过闸）。
//
// ★ `GuestAtomicKind` 只用于诊断 / stderr 行，不参与放行判据（三种都该停）。
#pragma once

#include <cstdint>
#include <cstdio>

#include "runtime/insn.h"
#include "runtime/x86.h"

namespace lift {

enum class GuestAtomicKind : std::uint8_t {
    LockPrefix = 0,  // 带 `lock` 前缀、且是**有写副作用**的 RMW
    Interlocked = 1, // `Interlocked*` shim（普通 rd/wr 实现，未建模原子性）
    XchgMem = 2,     // 带内存操作数的 `xchg`（隐式 lock）
};

// 这条指令是不是"未建模的原子 RMW"？
//
// ★ 只认**写副作用**：`bt` 只读、`cmp/test` 没有 `lock` 形态 ⇒ 不进闸（G5）。
// ★ `lock` 只从 decoder 来（`decode.cpp:366`）；本函数 ⛔ 不重新解码，只看 `Insn` 的现有字段。
// ★ 宁可宽、不要漏：`lock` 出现在表内 op 上就闸（包括非法组合），因为"静默按单线程语义执行"
//   正是本闸要消掉的失效形状。
inline bool guestAtomicKindOf(const Insn& in, GuestAtomicKind* out) {
    if (in.lock) {
        switch (in.op) {
            case Op::Xchg:
            case Op::Xadd:
            case Op::Cmpxchg:
            case Op::Add:
            case Op::Or:
            case Op::And:
            case Op::Sub:
            case Op::Xor:
            case Op::Adc:
            case Op::Sbb:
            case Op::Inc:
            case Op::Dec:
            case Op::Neg:
            case Op::Not:
            case Op::Bts:
            case Op::Btr:
            case Op::Btc:
                // ⛔ 不含 `Op::Bt`（只读）、`Cmp` / `Test`（无写副作用）。
                if (out != nullptr) *out = GuestAtomicKind::LockPrefix;
                return true;
            default:
                // `lock` 出现在表外 op 上：不是"有写副作用的 RMW"⇒ 不闸（也⛔ 不猜）。
                break;
        }
    }
    // `xchg` 的隐式 lock：任一操作数是内存。两个寄存器 ⇒ 不闸（无内存副作用）。
    if (in.op == Op::Xchg &&
        (in.op0().kind == OpKind::Mem || in.op1().kind == OpKind::Mem)) {
        if (out != nullptr) *out = GuestAtomicKind::XchgMem;
        return true;
    }
    return false;
}

// 原子操作闸：`winmm` 的第二 guest 上下文 / 任何非主线程、非音频 feeder 的执行流
// 执行未建模的原子 RMW ⇒ **响亮停**。
//
// ★ 放行面（顺序即优先级）：
//   · `cpu.guest_thread_is_main`：主线程语义**逐位不变**（P3 的硬要求）；
//   · `cpu.audio_feeder`：音频 feeder 的显式豁免（P3-2 的裁决；它的私有副本拷贝了主线程的
//     `guest_thread_is_main == true`，但本闸不靠那个巧合）。
// ★ 停机面：`running=false` + `stop_kind=Trap` + **静态字面量** `stop_why`（⛔ 不指向
//   `thread_local` 缓冲：P4 的宿主可能在 join 之后读它）+ 两个 `X86` 末尾的诊断字段 + 一行 stderr。
// ★ ⛔ 不分配、不加锁、不做全局容器（主线程快路径只有两个 bool 读）。
inline bool guestAtomicGate(X86& cpu, std::uint32_t ea, GuestAtomicKind kind, const char* api) {
    if (cpu.guest_thread_is_main || cpu.audio_feeder) return true;
    cpu.running = false;
    cpu.stop_kind = HostStopKind::Trap;
    cpu.stop_why = "winmm: guest 原子指令/Interlocked 未建模";
    cpu.atomic_stop_ea = ea;
    cpu.atomic_stop_api = api;
    std::fprintf(stderr,
                 "[atomic] winmm 上下文执行了未建模的原子操作（ea=0x%08X kind=%u api=%s）\n",
                 static_cast<unsigned>(ea), static_cast<unsigned>(kind),
                 api != nullptr ? api : "(insn)");
    return false;
}

}  // namespace lift
