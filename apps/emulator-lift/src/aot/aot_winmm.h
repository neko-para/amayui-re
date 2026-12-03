// emulator-lift · AOT 臂的 winmm 定时器 runner（P4 · C-1）
//
// ★ 本文件**一行 guest 语义都不写**（与 `aot_feeder.cpp` 同一口径）：只做
//   EA → 派发表 / 桩 EA → `lift_shim_id` 的路由、三个合成 EA 的识别、SEH 边界的哨兵、
//   以及失败面的表达。语义全在生成物（IR）与 shim 里。
//
// ★ 它跑在 `WinmmTimerService` 的**服务线程**上（设计 §1.3 / §1.5）：
//   `WinmmContext` 提供第二 `X86` / 1 MiB 栈 / TEB / TLS / 自己的 `Seh` / `GuestCallStack`；
//   本类只把"一次 TimeProc 回调"执行完并把 `WinmmRunStats` 交给服务。
//
// ★ 主 cpu 快照（C0-1）：`prepare` 的 `source` **必须是主线程在 run 开头拍的快照**，不能是
//   "首次 arm 的调用方线程"的活 `X86`（首次 arm 可能来自 audio feeder 线程 ⇒ 整份拷贝正在被
//   主线程改写的 `X86` = 数据竞争）。⇒ `captureMainCpu()` 在 `AotHost::run()` 的
//   `audio_.begin()` **之前**拍快照，`prepare` 只读它。
//   ★ P4 · B-1：`X86` 快照**不够** —— `WinmmContext::prepare` 还要整页拷主 TEB，而那是**活 guest
//     内存**（AOT 主循环不每块持令牌 ⇒ feeder 首 arm 时与主线程的 `fs:[…]` 写并发）。⇒
//     `captureMainCpu` 把 `fs_base` 指向的 4 KiB **一起拍**进 `teb_snapshot_`，`prepare` 传这个缓冲。
//   ⚠ 快照是 **run 开头**的 `cpu_` / TEB 页，不是 arm 时刻的现场：`WinmmContext::prepare` 真正需要的
//     只有 `proc/host/shims/mem/fs_base` + 进程级 `ShimState` 字段（run 内不变），寄存器 / insns /
//     running / stop_* / host_call_depth 都会被 `prepare` 覆盖或清掉。⛔ 不要拿快照当"arm 时刻现场"。
//
// ★ 派发统计（设计 §2.1）：非桩 EA 用 `aot::lookup(ea, ds, nullptr)`（**取统计**，不是
//   `lookupUncounted`），收口把本线程 `DispatchStats` 拷进 `WinmmRunStats` 再 `resetDispatchStats()`。
//   `max_probes` 在 `comparisons == nullptr` 时不记 ⇒ 恒 0（没记，不是量到 0）。
#pragma once

#include <array>
#include <cstdint>
#include <mutex>
#include <string>

#include "runtime/winmm_timers.h"
#include "runtime/x86.h"

namespace lift {

struct GuestLayout;
class GuestMemory;
class ShimRegistry;
class WinmmContext;

namespace aot {

class AotWinmmRunner final : public WinmmRunner {
public:
    AotWinmmRunner() = default;
    AotWinmmRunner(const AotWinmmRunner&) = delete;
    AotWinmmRunner& operator=(const AotWinmmRunner&) = delete;

    // `AotHost::init()` 里调；只存指针 / 引用，不拥有。
    // ★ `main_cpu` = 主线程的 `X86`（不作为执行源；`captureMainCpu` 从它拍快照）。
    void bind(WinmmContext& ctx, X86& main_cpu, GuestMemory& mem, const GuestLayout& layout,
              const ShimRegistry& shims, WinmmTimerService& service);

    // `AotHost::run()` 开头（`audio_.begin()` **之前**）调：把主 cpu 拍成快照（见文件头 C0-1）。
    // ★ P4 · B-1：连主 TEB 的 **4 KiB 页内容**一起拍（`teb_snapshot_`）—— 否则 `prepare` 仍会从
    //   `source.fs_base` 读主 TEB 的**活内存**，与主线程的 `fs:[…]` 写并发（AOT 主循环不每块持令牌）。
    //   快照时 `fs_base` 不可读（未提交 / 为 0）⇒ `teb_captured_ = false`，`prepare` 会响亮拒绝。
    void captureMainCpu(const X86& cpu);

    // 硬前置（任一不满足 ⇒ false + `err`）：
    //   · `bind()` / `captureMainCpu()` 都调过；**主 TEB 页快照已拍**、且 `snapshot_.fs_base` 仍可读；
    //   · `lift::liftDynLookup != nullptr`（回调里生成代码的间接 jmp/call 走它）；
    //   · `ctx_.cpu().winmm == service_`（回调里再 `timeSetEvent` 回到同一张表）。
    // ★ 在**调用方线程 / 持 guest 令牌**里执行（`WinmmTimerService::startIfNeeded` 保证）：
    //   `WinmmContext::prepare` 要提交三页，并从 `teb_snapshot_` 构造第二 TEB。
    // ★ 用一把自己的 `prepare_mu_` 串行化：两个并发首 arm 可能都进到这里，而 `prepare` 的
    //   "首次装配"路径会写同一份 `X86` / 提交同一组页（`WinmmContext` 自己不带锁）。
    bool prepare(std::string* err) override;

    // 服务线程上跑一次 TimeProc。`stats` 可空；失败 ⇒ false + `err`（服务据此置 failed）。
    bool run(const WinmmTimerFire& fire, WinmmRunStats* stats, std::string* err) override;

private:
    enum class Pump : std::uint8_t { NotHandled, Handled, Stop };
    // ① `GuestCallStack::kContinuationEa`（`guest_call.h`）—— 与主循环同形。
    Pump pumpContinuation(std::string* err);
    // ③ SEH 派发 —— 照 `AotHost::pumpSeh` 的判据，但边界用**本上下文自己的**栈顶 /
    //    `seh_guest_boundary_`（`AotHost` 那份属于主线程状态机）。
    Pump pumpSeh(std::string* err);

    bool bound_ = false;
    bool captured_ = false;
    // 主 TEB 页（4 KiB）的**内容快照**：`prepare` 只从它构造第二 TEB（C0-1 的 TEB 页残余）。
    bool teb_captured_ = false;
    static constexpr std::uint32_t kTebPageBytes = 0x1000u;
    std::array<std::uint8_t, kTebPageBytes> teb_snapshot_{};
    WinmmContext* ctx_ = nullptr;
    X86* main_cpu_ = nullptr;
    GuestMemory* mem_ = nullptr;
    const GuestLayout* layout_ = nullptr;
    const ShimRegistry* shims_ = nullptr;
    WinmmTimerService* service_ = nullptr;
    X86 snapshot_;  // run 开头拍的主 cpu 快照；prepare 只读它
    std::mutex prepare_mu_;
    std::uint32_t seh_guest_boundary_ = 0;
};

}  // namespace aot
}  // namespace lift
