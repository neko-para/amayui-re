// emulator-lift · P2a 原型：canonical guest state 的 C++ 镜像（设计 v10/v11 §3.1 的第一层）
//
// ★ 唯一用途：`ProtoHost.state` 与 `X86` 的前 268 B 是**同一布局** ⇒
//   `@lift_proto_begin` / `@lift_proto_end` 可以用一次 268 B memcpy 完成
//   canonical ↔ cpu_ 的搬迁。第二层断言（对真实 `X86` 的 offsetof）在 `lift_abi.cpp`。
//
// ⛔ 这不是生产 ABI：P2a 只切一个函数（`lift_cc_42C74E`），`HostCtx` 仍是原型类型。
//    正式 P2 的 `HostCtx` 见设计 §4.3（`state` 第一个字段 + `cpu` 指针 + 其它服务）。
#pragma once

#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace lift {
struct X86;  // 全类型在 `core/x86.h`；这里只需要指针
namespace proto {

// 设计 v10/v11 §3.1 的 C 镜像（字段名与 §11 的 probe 一致；`pad1` 是显式 1 B）。
struct GuestRegs {
    std::uint32_t r[8];
    std::uint32_t eflags;
    std::uint32_t eip;
};
struct GuestSeg {
    std::uint16_t seg[6];
    std::uint32_t fs_base;
    std::uint32_t gs_base;
};
struct GuestFPU {
    double st[8];
    std::uint16_t cw;
    std::uint16_t sw;
    std::uint8_t top;
    std::uint8_t pad1;
    std::uint16_t tag;
};
struct GuestXMM {
    std::uint64_t q[8][2];
};
struct GuestState {
    GuestRegs r;
    GuestSeg s;
    std::uint32_t pad0;
    GuestFPU f;
    GuestXMM x;
    std::uint32_t mxcsr;
    std::uint32_t pad2;
};

// 8 B 的 D-ABI 返回（§3.3）；Win64 / ARM64 都是寄存器返回（P1 已实测）。
struct GuestRet {
    std::uint32_t status;
    std::uint32_t detail;
};
// 16 B 的入口项（§3.7）；Win64 是隐藏 sret，ARM64 是 x0/x1（P1 已实测）。
struct LiftEntry {
    std::uint32_t kind;
    void* fn;
};

static_assert(sizeof(GuestRegs) == 40, "GuestRegs 必须 40 B");
static_assert(sizeof(GuestSeg) == 20, "GuestSeg 必须 20 B");
static_assert(sizeof(GuestFPU) == 72, "GuestFPU 必须 72 B");
static_assert(sizeof(GuestXMM) == 128, "GuestXMM 必须 128 B");
static_assert(sizeof(GuestState) == 272, "GuestState 必须 272 B");
static_assert(alignof(GuestState) == 8, "GuestState 必须 8 对齐");
static_assert(offsetof(GuestState, s) == 40, "GuestState.s 必须 +40");
static_assert(offsetof(GuestState, pad0) == 60, "GuestState.pad0 必须 +60");
static_assert(offsetof(GuestState, f) == 64, "GuestState.f 必须 +64");
static_assert(offsetof(GuestState, x) == 136, "GuestState.x 必须 +136");
static_assert(offsetof(GuestState, mxcsr) == 264, "GuestState.mxcsr 必须 +264");
static_assert(offsetof(GuestState, pad2) == 268, "GuestState.pad2 必须 +268");
static_assert(offsetof(GuestFPU, top) == 68, "GuestFPU.top 必须 +68（GuestState +132）");
static_assert(offsetof(GuestFPU, pad1) == 69, "GuestFPU.pad1 必须 +69（GuestState +133）");
static_assert(offsetof(GuestFPU, tag) == 70, "GuestFPU.tag 必须 +70（GuestState +134）");
static_assert(sizeof(GuestRet) == 8, "GuestRet 必须 8 B");
static_assert(sizeof(LiftEntry) == 16, "LiftEntry 必须 16 B");
static_assert(alignof(LiftEntry) == 8, "LiftEntry 必须 8 对齐");
static_assert(std::is_trivially_copyable_v<GuestState>, "GuestState 必须可平凡拷贝");

// 同步区间 = 0..267（§3.8 的 host 边界）；268..271 是 pad2 / X86 的隐式 pad，不参与语义。
constexpr std::size_t kSyncBytes = 268;
static_assert(kSyncBytes <= sizeof(GuestState), "268 B 同步区间必须在 GuestState 内");

// P2a 的 canonical HostCtx（**原型**）：`state` 必须在 +0（`@guest_state(%host)` = gep i8 0）。
struct ProtoHost {
    GuestState state;
    X86* cpu;
};
static_assert(offsetof(ProtoHost, state) == 0, "ProtoHost.state 必须在 +0");

// 一次性读数（`run_app.cpp` 收口打一行；⛔ 不进判据）。
//   ★ P2b v1：`copies` = **整块 268 B 同步的次数**（每次 `lift_proto_begin` / `lift_proto_end` 各 +1）；
//     v1 的正常 dispatch 不再调用这两个 helper ⇒ `copies` / `bytes` 应为 0。
//     字段级 live-in / live-out 同步是生成的 IR（static 计数在报告里），**不并入** `bytes`
//     （单位不同，§3.6 的分母纪律）。
struct ProtoDabiStats {
    std::uint64_t dispatches;
    std::uint64_t copies;  // 268 B memcpy 次数（v1 = 0）
    std::uint64_t bytes;   // = 268 × copies（v1 = 0）
    // ★ P2b-2：D→D 站点的观察次数（正常 dispatch 不搬整块）。
    std::uint64_t d2d_calls;
    // ★ P2b-3：D→D 站点里 **callee status 0 返回** 的次数（`d2d-calls` 只数"进入站点"）。
    std::uint64_t d2d_ok;
    // ★ P2b-3：D↔old 桥的站点数 / 字节（helper 侧 40 B in + 40 B out；发射器侧 40 B store + 36 B load
    //   单列在报告里 —— 单位与 `bytes` 不同，⛔ 不合并）。
    std::uint64_t bridge_calls;
    std::uint64_t bridge_bytes;
    // ★ P2b-4：`@lift_shim_post` 的按类读数（⛔ 都不进语义判据；只证明每条臂真的执行过）。
    //   `shim_post` = 进入 adapter 次数 · `stub` = ③（桩页跑 shim）· `step` = ⑤（嵌套一步）·
    //   `cb` = ④（分类命中、交回宿主）· `stop` = 保留值 / ③ 上界 / ⑤ miss 的响亮停 ·
    //   `ok` = ①（status 0 回到 resume）· `shim_bytes` = ③ 的 2×40 B/次（`GuestRegs`；⛔ 本原型
    //   canonical 只有 40 B 活镜像 ⇒ 不是 v14 的 2×268 B，也不是 `host_bytes`）。
    std::uint64_t shim_post;
    std::uint64_t shim_post_stub;
    std::uint64_t shim_post_step;
    std::uint64_t shim_post_cb;
    std::uint64_t shim_post_cb_deg;  // ④ 命中 active 但**入口不匹配** ⇒ ⑤ 降级一次（v14 §4.6 / M42）
    std::uint64_t shim_post_stop;
    std::uint64_t shim_post_ok;
    std::uint64_t shim_bytes;
};

// `lift_abi.cpp` 里的 thread-local 实例 / 计数器。
ProtoHost& protoHost();
ProtoDabiStats protoDabiStats();

}  // namespace proto
}  // namespace lift
