// emulator-lift · **进程级**标量（第二 guest 上下文必须共享的那一份）
//
// ★ 为什么单独一个类型（设计 v2 §1.2 #3 / §2.5 / §2.8 #3 / #12）：
//   `va_cursor` / `va_limit` / guest thread id 发号 / TLS 槽位位图都是**进程**属性，不是线程属性。
//   `winmm` 的第二 `X86` 是主 `X86` 的整份拷贝（`winmm_cpu_ = *cpu_`，照 `audio_cpu_` 的形状），
//   若这些标量留在 `ShimState` 里，第二上下文会拿到**另一份副本** ⇒ `VirtualAlloc` 重叠地址 /
//   CreateThread 与 winmm 拿到同一个 guest 可见 id / 两条执行流的 TLS 槽号空间分裂。
//   ⇒ 装配后的宿主（`Machine` / `AotHost`）各拥有一个 `ProcessState`，交 `X86::proc`（非拥有指针）；
//     第二 `X86` 只**共享同一个指针**。
//
// ★ 没有 `X86::proc` 的旧夹具走 `ShimState` 的旧字段（`va_cursor` / `va_limit` /
//   `next_pseudo_thread_id`）—— 统一入口是 `x86.h` 的 `processOf(cpu)`（一个**视图**：两条存储
//   二选一，⛔ 不复制存储）。为什么不是"让 `ShimState` 派生自 `ProcessState`"：
//   那会让 `X86` 变成**非 standard-layout** ⇒ `lift_abi.cpp` 的 17 条
//   `offsetof(X86, fpu / fs_base / xmm / mxcsr / seg…)` 契约断言在 `-Winvalid-offsetof`
//   （`/W4 /WX`）下当场构建红。布局是生成代码契约（见 `x87_layout.h`），⛔ 不能为省一层视图去动它。
#pragma once

#include <cstdint>

namespace lift {

struct ProcessState {
    // `VirtualAlloc(addr==0)` 的 bump 指针与上界（`kernel32_mem.cpp` 唯一读写点）。
    std::uint32_t va_cursor = 0;
    std::uint32_t va_limit = 0;

    // 唯一发号器（设计 P0-5）：`CreateThread` 伪线程 / 音频 feeder / winmm 三条创建路径都走它。
    // 起点 0x1008、步进 4 = 旧 `ShimState::next_pseudo_thread_id` 的口径（trace 逐位不变）。
    std::uint32_t next_guest_thread_id = 0x00001008u;

    // TLS **槽位位图**的 guest 地址（设计 §2.5）：槽位表是进程级的，不能跟着某个线程的数组页走。
    // 装配期 = `GuestLayout::tls_array_ea + kTlsBookOff(0x100)`；0 = 未装配
    // ⇒ `kernel32_error_tls.cpp` 回退到旧的 `array_ea + 0x100`（旧夹具语义）。
    std::uint32_t tls_bitmap_ea = 0;

    std::uint32_t allocGuestThreadId() {
        const std::uint32_t id = next_guest_thread_id;
        next_guest_thread_id += 4u;
        return id;
    }
};

}  // namespace lift
