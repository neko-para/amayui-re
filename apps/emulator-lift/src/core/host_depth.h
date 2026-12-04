// emulator-lift · **I6：宿主 call 深度守卫**（AOT 臂）
//
// ★ 为什么需要它（`.tmp/aot-gpr-ssa/s7-poison/design.md` §3.1 的 I6）：S7 的"宿主 call"是生成代码里
//   一条**直接** `call i32 @lift_cc_<root>`（`lift_gen_emit.cpp` 的 `emitCall`），而不是回 trampoline。
//   于是"guest 调用链"会**叠成宿主栈帧**：链有多深，宿主栈就吃多少。design §3.1 把这条列为
//   上抛链 6 条不变量里**唯一没有守卫**的一条，而传染条款放宽（`--s7-contagion-relax`）会把平均
//   链长推高 ⇒ 落地前置就是这条可观测、可 loud 停的守卫。
//
// ★ 为什么探针在 `lift_tick`（`runtime/lift_abi.cpp`）而不是"每条 `lift_cc_*` 进出各一次"：
//   后者要给**每一份** `.ll` 的每个函数加进/出代码 ⇒ 回退档（`--no-contagion-relax`）就不可能
//   与基线逐字节相同（设计 §8 的硬约束 2）。而 `lift_tick` 是**每个块边界都会调**的宿主函数
//   （发射器 `flushTick()`），且它是在**最深的那一帧里**被调的 ⇒ 它的宿主帧地址就是当前
//   `lift_cc_*` 嵌套深度的一个直接读数（栈向下长，地址越小越深）。
//   ⇒ 零 IR 改动、两档（ON/OFF）同一份探针、A/B 不被"一边多一层仪器"污染。
//
// ★ 热路径只加**一次比较**（`frame < s.low`，见 `hostCallDepthProbe`）：`low` = 到目前见过的
//   **最低**栈地址。更深的记录（= 新的最大深度）和越限都只在"打破记录"那一刻才进慢路径
//   （`hostCallDepthDeeper`，`noinline`）⇒ 逐 tick 的跟踪/读数**不额外花钱**。
//   为什么必须是"打破记录"而不是"每个 tick 都判两次"：`lift_tick` 会被 LTO 内联进 **74,691 个**
//   站点（`out/aot` 实测），多一条比较就多 ~12 B × 74,691 ≈ 0.9 MB 的 `__text`。
//
// ★ 状态为什么挂在 `X86` 上（`runtime/x86.h` 的 `X86::host_call_depth`）而不是进程级全局：
//   生成物把 `lift_tick` 声明成 `declare void @lift_tick(ptr, i32) argmemonly nounwind willreturn`
//   （`lift_gen_emit.cpp` 的模块头）。`argmemonly` 的契约是"只读写**指针参数所指**的内存" ⇒
//   探针只许碰 `%cpu` 的字段（⛔ 不许读全局 / TLS，那会破契约）。挂在 `X86` 上还顺带把
//   **线程隔离**做对了：`AudioEngine` 的 `audio_cpu_` 是另一份 `X86` 副本（另一条宿主栈），
//   它的 `low == 0` ⇒ feeder 线程上的 tick 不探测（两份栈的地址不可比）。
//
// ★ 口径（"深度"是什么）：`depth = base - frame`，单位**字节**（`base` = `AotHost::run` 安装守卫
//   那一刻的宿主栈地址）。⛔ 不是"宿主帧数"：帧大小随函数变（每个 `lift_cc_*` 的栈帧由 LLVM 定），
//   按字节才是**资源**判据（"宿主栈还能吃多少"）；帧数只能当量级参考。
//   ⚠ 已知偏差（如实记账）：`lift_tick` 若被 LTO 内联进 `lift_cc_*`，`__builtin_frame_address(0)`
//     读到的是**调用方**的帧；未内联时多一层 `lift_tick` 自己的帧（几百字节的常量偏移）。
//     两者混在同一份二进制里 ⇒ 读数有"一个帧大小"量级的抖动。守卫的上限按**远大于**这个抖动
//     设（缺省 1 MiB），抖动不影响判据。
//
// ★ 停机：越限 ⇒ 打**一行**点名 `depth` / `EA` / `limit` 的诊断，然后 `std::_Exit(70)`。
//   ⛔ 不静默、⛔ 不继续往下跑（再深就可能把宿主栈吃掉 = 宿主 crash，那不是可接的 guest fault）。
//   为什么在这里 `_Exit` 而不是"置停 + 回 trampoline"：`lift_tick` 返回 `void`，生成代码在它之后
//   会继续执行（下一次 `kLiftHalt` 检查可能在很深之后）⇒ "等到能优雅停"本身就可能是溢出窗口。
//   与 `lift_one` / `lift_rep_bulk` 的空指针路径同一条纪律（点名 + `_Exit`）。
#pragma once

#include <cstdint>
#include <cstdio>
#include <cstdlib>

#if defined(_MSC_VER)
#define LIFT_HOST_NOINLINE __declspec(noinline)
#else
#define LIFT_HOST_NOINLINE __attribute__((noinline))
#endif

#if defined(__clang__) || defined(__GNUC__)
#define LIFT_HOST_FRAME_ADDRESS() (reinterpret_cast<std::uintptr_t>(__builtin_frame_address(0)))
#else
#include <intrin.h>
#define LIFT_HOST_FRAME_ADDRESS() (reinterpret_cast<std::uintptr_t>(_AddressOfReturnAddress()))
#endif

namespace lift {

// 越限的退出码（与 guest fault 的 3 / host fault 的 4 分开 ⇒ 自动化能靠退出码认出来）。
constexpr int kHostCallDepthExitCode = 70;

struct HostCallDepth {
    // ★ **热路径只读这一格**（`*_probe` 里唯一被比较的字段）。
    //   · 0 ⇒ 守卫**未安装**（解释器 / feeder 副本 / `LIFT_AOT_HOST_DEPTH_LIMIT=0`）：
    //     任何真实栈地址都 `< 0` 为假 ⇒ 逐 tick 零探测（仍付一次 load + cmp + 分支）。
    //   · 安装时 = `base`（跟踪开）或 `limit_addr`（跟踪关）⇒ 只在"打破记录 / 越限"时进慢路径。
    std::uintptr_t low = 0;
    std::uintptr_t base = 0;         // 安装时的宿主栈地址（depth = base - frame）
    std::uintptr_t limit_addr = 0;   // 触发水位（frame < 它 ⇒ 越限）；0 = 无上限（只读数）
    std::uint64_t used_max = 0;      // 观测到的最大 depth（**字节**；readout 用）
    std::uint32_t max_ea = 0;        // 最大深度那一刻的 guest 块 EA（`%cpu->eip`）
    std::uint32_t limit = 0;         // 上限（字节；只用于打印）
    bool track = false;              // 是否跟踪 max（readout 用；守卫本身不受它影响）
};

// 越限的唯一出口（`lift_abi.cpp`）：一行诊断 + `std::_Exit(kHostCallDepthExitCode)`。
[[noreturn]] void hostCallDepthOverflow(const HostCallDepth& s, std::uintptr_t frame, std::uint32_t ea);

// 慢路径：`frame` 打破了 `s.low` 的**记录**（更深）⇒ 更新读数，并在越过 `limit_addr` 时 loud 停。
// ⛔ `noinline`：它会被内联进 `lift_tick` 的 74,691 个实例，内联就等于把整段诊断复制 7 万份。
LIFT_HOST_NOINLINE void hostCallDepthDeeper(HostCallDepth& s, std::uintptr_t frame, std::uint32_t ea);

// 逐 tick 探针：**只有一次比较**（见上）。`ea` 只在慢路径用到。
inline void hostCallDepthProbe(HostCallDepth& s, std::uintptr_t frame, std::uint32_t ea) {
    if (frame < s.low) hostCallDepthDeeper(s, frame, ea);
}

}  // namespace lift
