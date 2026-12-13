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

// ---------------------------------------------------------------------------------------
// P2b-5：宿主上下文（`HostCtx`）。`state` 必须在 +0（`@guest_state(%host)` = gep i8 0）。
//
// ★ 三份上下文 = **三条宿主线程各一份** `thread_local HostCtx`：
//     主派发循环（`AotHost::run`）/ 音频 feeder（`AudioEngine` 的 feeder 线程）/
//     winmm 定时器（`AotWinmmRunner` 的服务线程）。三份 `state` / `role` / `stats` **每线程一份**；
//     `GuestMemory` / `ShimRegistry` / `Seh` 仍按各自线程的现有对象（⛔ 本类型不复制 `X86`）。
//   ★ P2b-6：计数器按 `role` 分栏（`g_proto_ctr[4][…]`，读面 `ProtoDabiStats::by_role`）；
//     `state` 仍是线程私有的，⛔ 不要把"分栏"读成"三份 state 在全局各有一份"。
//   ★ `role` / `cpu` / `ret_sentinel` / `seh` 只是**读数与接线**：`cpu` 指向本线程的 `X86`，
//     `state` 是它的 0..267 活镜像（P2b-5 仍只有 40 B 是活镜像，见 `lift_proto_shim_stub` 的注记）。
//   ★ `stats` = 计数器 **opt-in**（v14 §8.3）：false ⇒ 所有 `g_proto_*` 的 fetch_add 不执行。
//     打开 = `LIFT_PROTO_DABI_STATS=1`（每个线程第一次 `lift_proto_host` 时读一次 env）。
// ---------------------------------------------------------------------------------------
enum class HostCtxRole : std::uint32_t { Main = 0, Feeder = 1, Winmm = 2, Seh = 3 };

struct HostCtx {
    GuestState state;            // +0（kHostCtxStateOff = 0）
    X86* cpu;                    // 本上下文执行的 `X86`（⛔ 不复制）
    void* seh;                   // 宿主 SEH 状态机（本原型 nullptr；⛔ 不改 seh.cpp）
    HostCtxRole role = HostCtxRole::Main;  // 主 / feeder / winmm / SEH 泵
    std::uint32_t ret_sentinel = 0;        // 本上下文的发号哨兵（ShimRegistry；0 = 未发号）
    bool stats = false;                    // 计数器 opt-in（默认 false）
};
static_assert(offsetof(HostCtx, state) == 0, "HostCtx.state 必须在 +0（kHostCtxStateOff）");
static_assert(offsetof(HostCtx, cpu) == 272, "HostCtx.cpu 必须在 +272（state 之后）");

// ★ 旧名保留：P2b-2/3/4 的报告与代码把这份原型叫 `ProtoHost`。⛔ 不要新增用法。
using ProtoHost = HostCtx;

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
    //   `bound` = ⑤ 的 64 步预算耗尽 ⇒ HANDOFF（2026-12-14 起，⛔ 不再计入 `stop`）·
    //   `ok` = ①（status 0 回到 resume）· `shim_bytes` = ③ 的 2×40 B/次（`GuestRegs`；⛔ 本原型
    //   canonical 只有 40 B 活镜像 ⇒ 不是 v14 的 2×268 B，也不是 `host_bytes`）。
    std::uint64_t shim_post;
    std::uint64_t shim_post_stub;
    std::uint64_t shim_post_step;
    std::uint64_t shim_post_cb;
    std::uint64_t shim_post_cb_deg;  // ④ 命中 active 但**入口不匹配** ⇒ ⑤ 降级一次（v14 §4.6 / M42）
    std::uint64_t shim_post_stop;
    std::uint64_t shim_post_bound;
    std::uint64_t shim_post_ok;
    std::uint64_t shim_bytes;
    // ★ AOT v13 / S1b（REQ-01M9R2K5NYTBZAGJEP1G009TA1）：`%ShimOut` 薄壳的读数。
    //   `shim_shell` = 薄壳**真的执行**的次数（需求单判据 2：`≥1` 才算"新路径被走到"）；
    //   只在 `LIFT_PROTO_DABI_STATS=1` 时记账（与其它 `g_proto_ctr` 同一 opt-in 门）。
    //   `shim_shell_esp_bad` = `%ShimOut.esp` 与 `sp + ShimOutcome::cleanup` 不一致的次数（判据 3）。
    //   ★ 复审 P2：它是**无条件**计数（不过 stats 门；正常路径 0 次写入）⇒ 默认档也留得下痕迹；
    //     run 结束时非 0 会**无条件**单独打一行（见 `run_app.cpp`），0 次一行都不打。
    std::uint64_t shim_shell;
    std::uint64_t shim_shell_esp_bad;
    // ★ P2b-5：rep 快路径（`@lift_proto_rep_bulk`）的按来源读数。
    //   `rep_bulk` = 调用次数 · `rep_bytes` = 2×40 B/次（本原型 canonical 的活镜像仍是 40 B；
    //   ⛔ 不是 v14 的 2×268 B）。与 ③ 的 `shim_bytes` **分开两栏**（分母不同，§8.3）。
    std::uint64_t rep_bulk;
    std::uint64_t rep_bytes;
    // ★ P2b-6：内联回调泵（`@lift_proto_callback_pump`）。
    //   `callback_pump` = 进入泵 · `callback_resume` = 一次回调在**同一个宿主调用**里跑完 ·
    //   `callback_not_entry` = 泵内入口不匹配 ⇒ ⑤ 降级一次。
    std::uint64_t callback_pump;
    std::uint64_t callback_resume;
    std::uint64_t callback_not_entry;
    // ★ P2b-6：跨分量出口的真续接。
    //   `cont_ok` = target 跑完并 `ret` 回**本函数的返回地址** ⇒ status 0 收口 · `cont_fallback` =
    //   target 拐去了别处 ⇒ HANDOFF（target 只执行一次）。
    std::uint64_t cont_ok;
    std::uint64_t cont_fallback;
    // ★ P2b-6：fault 冷块提交（`@lift_proto_fault_commit`；只写 GPR+eflags+eip，⛔ 不写 x87/XMM）。
    //   本原型只从 **fault 类停机**（hlt/int3/int/invalid）的冷块发射；没有这类指令 ⇒ 0
    //   （是"没有可发射的冷块"，不是"计数器未实现"）。
    std::uint64_t fault_state_store;
    // ★ P2b-6：host 边界单向同步（原型口径 = 40 B/次；⛔ 不是 v14 的 268 B）。
    //   正常 dispatch = 0；回调泵的 canonical→cpu / cpu→canonical 与续延 resume 记在这里。
    std::uint64_t host_bytes;
    std::uint64_t host_syncs_in;   // canonical → cpu
    std::uint64_t host_syncs_out;  // cpu → canonical
    // ★ AOT v13 / S4a（设计 §13.3.4）：宿主 → guest 的**同步调用**（`@lift_call_guest_sync`）。
    //   `sync_call` = 发起次数（**入口判据之前**；OFF 构建 / 不可用时不计）·
    //   `sync_call_ok` = status 0（真的跑到了 callee 自己的 `ret`）·
    //   `sync_call_stop` = 任何非 0 上行（Stop / SEH / HANDOFF / BAIL；⛔ 不吞）。
    //   判据 2 的唯一执行读数 = 在能触发该回调的 run 里 `sync_call >= 1`。
    std::uint64_t sync_call;
    std::uint64_t sync_call_ok;
    std::uint64_t sync_call_stop;
    // ★ P2b-5：三条宿主线程各自的 role（一次性读数；⛔ 不进语义判据）。
    std::uint32_t roles;  // bit i = `HostCtxRole(i)` 至少被一个线程登记过
    // ★ P2b-6：per-context 分栏（`g_proto_ctr[role][…]` 的关键列；主 / feeder / winmm / SEH）。
    struct RoleCol {
        std::uint64_t dispatches;
        std::uint64_t shim_bytes;
        std::uint64_t rep_bulk;
        std::uint64_t callback_pump;
        std::uint64_t fault_state_store;
    };
    RoleCol by_role[4];
};

// `lift_abi.cpp` 里的 thread-local 实例 / 计数器。
HostCtx& protoHost();
// ★ P2b-5：本线程的 role 登记（feeder / winmm 入口各调一次；主线程缺省 Main）。
void setHostCtxRole(HostCtxRole role);
HostCtxRole hostCtxRole();
// ★ P2b-5：计数器是否 opt-in 打开（`LIFT_PROTO_DABI_STATS=1`；缺省 false）。
bool protoStatsEnabled();
ProtoDabiStats protoDabiStats();

}  // namespace proto
}  // namespace lift
