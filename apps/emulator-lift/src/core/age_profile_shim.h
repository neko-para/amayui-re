// emulator-lift · **opcode profiler 的 shim 时间通道**（header-only；`--age-profile` 用）
//
// ★ 为什么需要它：`--age-profile` 的时间归属是"上一条 dispatch → 这一条 dispatch"的墙钟差。
//   如果一条 AGE opcode 的 handler 里调了 `IDirect3DTexture9::Release` 这类**宿主阻塞 shim**，
//   那段墙钟会整个落在这条 opcode 的 `total_ns` 里 —— 看起来像"这条 opcode 很慢"，其实是宿主。
//   ⇒ 在 **shim 的既有计时块**里把本次 shim 的墙钟同时累加到一个 thread-local，由下一次
//   脚本 dispatch 取走、归给上一条 opcode 的 `shim_ns`；`guest_ns = total_ns − shim_ns`。
//
// ★ 口径 / 边界（唯一一份；`design.md` 抄这里）：
//   · 只累加**主 guest 执行线程**的 shim（音频 feeder 线程有自己的 TLS；它的 shim 不会被
//     任何 opcode 取走 —— 那本来就不在脚本派发路径上）。
//   · 计时区间 = `shims.cpp` 的 `invokePrepared` 里**取到 guest 令牌之后 → `def.fn` 返回之后**
//     （与 `--profile` 的 `shim:` / `slow-frame` 的 `shim_ms` **同一对取时点**，不是第二套仪器）。
//   · 帧边界 / 收档时**丢弃**未取走的 TLS（那段属于 residual，⛔ 不摊给 opcode）。
//   · 缺省关：`shims.cpp` 每 shim 只多一次 relaxed atomic load；不读时钟、不加计数。
//     （`--profile` 开着时那段计时本来就在，本通道只是多一次加法。）
//
// ★ 分层：本头在 `core/` —— writer 是 `host/age_insn_profile.cpp`，reader 是 `core/shims.cpp`；
//   ⛔ 不要让 core 反向 include host。
#pragma once

#include <atomic>
#include <cstdint>

namespace lift {

/** 本线程自上次脚本 dispatch 以来累计的 shim 墙钟（ns）。只有闸门为真时才被累加。 */
inline thread_local std::uint64_t t_ageProfileShimNs = 0;

/** 闸门（writer = `host/age_insn_profile.cpp` 的 begin / finish；reader = `core/shims.cpp`）。 */
inline std::atomic<bool> g_ageProfileShimOn{false};

inline bool ageProfileShimTimingOn() {
    return g_ageProfileShimOn.load(std::memory_order_relaxed);
}

}  // namespace lift
