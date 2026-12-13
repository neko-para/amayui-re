// emulator-lift · AOT 臂的 winmm 定时器 runner 实现（P4 · C-1；契约见 `aot_winmm.h`）
//
// ★ 一行 guest 语义都不写：只做"EA → 派发表 / 桩 EA → lift_shim_id"的路由、三个合成 EA 的
//   识别、SEH 边界哨兵、以及错误面。语义全在生成物（IR）与 shim 里。
#include "aot/aot_winmm.h"

#include <cstdio>
#include <cstring>
#include <string>

#include "aot/aot_dispatch.h"        // `lookup` / `DispatchStats`（非桩 EA 的派发 + 统计）
#include "aot/guest_state.h"      // ★ P2b-5：本线程的 `HostCtx.role`（winmm 的第二上下文）
#include "core/fault_state.h"     // guest fault 现场（这条线程的登记 / 清除）
#include "core/guest_call.h"      // `GuestCallStack::kContinuationEa`
#include "aot/lift_abi.h"        // `lift_shim_id` / `kLiftHalt` / `liftDynLookup`
#include "core/memory.h"          // `GuestMemory::host` / `rd32`
#include "core/seh.h"             // `SehStep` / `kSehDispatchEa`
#include "core/shims.h"           // `ShimRegistry::byStubEa` / `stubPage`
#include "win32-obj/winmm_context.h"   // `WinmmContext::prepare/resetRun/beginFrame/endFrame/...`

namespace lift {
namespace aot {

void AotWinmmRunner::bind(WinmmContext& ctx, X86& main_cpu, GuestMemory& mem,
                          const GuestLayout& layout, const ShimRegistry& shims,
                          WinmmTimerService& service) {
    ctx_ = &ctx;
    main_cpu_ = &main_cpu;
    mem_ = &mem;
    layout_ = &layout;
    shims_ = &shims;
    service_ = &service;
    bound_ = true;
}

void AotWinmmRunner::captureMainCpu(const X86& cpu) {
    // ★ 位置由调用方保证（`AotHost::run()` 开头、`audio_.begin()` 之前）——见文件头 C0-1。
    snapshot_ = cpu;
    captured_ = true;
    // ★ P4 · B-1：连主 TEB 的 **4 KiB 页内容**一起拍。否则 `prepare` 仍会从 `source.fs_base`
    //   读主 TEB 的活内存：首次 arm 可能来自 audio feeder，而 AOT 主循环不每块持令牌 ⇒ 与主线程的
    //   `fs:[…]` 写并发 = UB。这里拍完之后 `prepare` 只读 `teb_snapshot_`。
    teb_captured_ = false;
    if (mem_ != nullptr && cpu.fs_base != 0 && mem_->committed(cpu.fs_base, kTebPageBytes)) {
        std::memcpy(teb_snapshot_.data(), mem_->host(cpu.fs_base), kTebPageBytes);
        teb_captured_ = true;
    }
}

bool AotWinmmRunner::prepare(std::string* err) {
    // ★ 两个并发首 arm（主线程 + audio feeder）可能都进到这里；`WinmmContext::prepare` 不带锁 ⇒
    //   用它自己的锁串行化，避免两个线程同时写同一份 `winmm_cpu_` / 提交同一组页。
    std::lock_guard<std::mutex> lock(prepare_mu_);
    if (!bound_ || !captured_ || ctx_ == nullptr || main_cpu_ == nullptr || mem_ == nullptr ||
        layout_ == nullptr || shims_ == nullptr || service_ == nullptr) {
        if (err != nullptr) *err = "winmm: AotWinmmRunner 未 bind / 未 captureMainCpu";
        return false;
    }
    if (lift::liftDynLookup == nullptr) {
        // 回调里生成代码的间接 `jmp/call` 走这个全局指针（唯一写点是 `AotHost::run` 开头）。
        // 线程一定在 run() 之后才起 ⇒ 正常不会为空；这条断言防"把 setEvent 搬到别处"。
        if (err != nullptr)
            *err = "winmm: 派发表查找（liftDynLookup）未安装 ⇒ 回调里的间接跳转无法路由";
        return false;
    }
    // ★ P4 · B-1：主 TEB 页快照是 `prepare` 的唯一 TEB 源（不读活内存）。
    if (!teb_captured_) {
        if (err != nullptr)
            *err = "winmm: 主 TEB 页快照未拍（captureMainCpu 时 fs_base 为 0 / 该页未提交）";
        return false;
    }
    if (snapshot_.fs_base == 0 || !mem_->committed(snapshot_.fs_base, kTebPageBytes)) {
        if (err != nullptr) *err = "winmm: 主 TEB 的 fs_base 不可读（快照拍完之后被清掉 / 未提交）";
        return false;
    }
    if (!ctx_->prepare(snapshot_, *layout_, *mem_, teb_snapshot_.data(), service_, err)) return false;
    if (ctx_->cpu().winmm != service_) {
        // 回调里再 `timeSetEvent` / `timeKillEvent` 必须回到同一张表（`WinmmContext::prepare`
        // 把 `winmm` 写进第二 `X86`）。不成立 ⇒ 回调用的是另一张表，静默丢定时器。
        if (err != nullptr) *err = "winmm: 第二上下文的 cpu.winmm 不是本服务";
        return false;
    }
    return true;
}

AotWinmmRunner::Pump AotWinmmRunner::pumpContinuation(std::string* err) {
    X86& cpu = ctx_->cpu();
    std::string call_err;
    if (!ctx_->calls().resume(cpu, &call_err)) {
        if (err != nullptr) *err = call_err.empty() ? "winmm: guest 回调续延失败" : call_err;
        return Pump::Stop;
    }
    if (!cpu.running) {
        if (err != nullptr)
            *err = cpu.stop_why != nullptr ? cpu.stop_why : "winmm: guest 调用续延里主动结束运行";
        return Pump::Stop;
    }
    return Pump::Handled;
}

AotWinmmRunner::Pump AotWinmmRunner::pumpSeh(std::string* err) {
    // ★ 拆自 `AotHost::pumpSeh`（`aot_run.cpp`）：判据逐条相同，只有两处按本上下文改：
    //   ① 栈顶 = `ctx_->stackTop()`（不是 `setup_/layout_` 的主栈）；
    //   ② `seh_guest_boundary_` 是本 runner 自己的（主线程那份属于另一个状态机）。
    X86& cpu = ctx_->cpu();
    if (cpu.eip == kSehDispatchEa) {
        ctx_->seh().setDispatchPending(false);
        // "展开不许跨过宿主 guest 回调帧"的判据（真机上是 UB）。0 = 不在任何回调里。
        seh_guest_boundary_ = 0;
        const std::uint32_t stack_top = ctx_->stackTop();
        if (ctx_->calls().active()) {
            // 从当前 esp 往上找最内层回调帧：`GuestCallStack::start()` 在那一格写 `kContinuationEa`。
            for (std::uint32_t at = cpu.esp(); at + 4u <= stack_top; at += 4u) {
                if (mem_->rd32(at) == GuestCallStack::kContinuationEa) {
                    seh_guest_boundary_ = at;
                    break;
                }
            }
            if (seh_guest_boundary_ == 0) {
                if (err != nullptr)
                    *err = std::string("winmm: guest 异常发生在 GuestCallStack 回调里，但栈上找不到回调"
                                       "帧的返回槽（") +
                           (ctx_->calls().currentApi() ? ctx_->calls().currentApi() : "?") +
                           "）⇒ 无法证明展开不跨宿主帧";
                ctx_->seh().reset();
                cpu.running = false;
                return Pump::Stop;
            }
        } else {
            // 定时器帧的返回槽：`beginFrame` 把返回地址写在 `stack_top - 24`
            // （`WinmmContext` 的 `kTimerFrameBytes` = 5 参 + 返回地址）。
            seh_guest_boundary_ = stack_top - 24u;
        }
    }
    std::string why;
    const SehStep s = ctx_->seh().step(cpu, *mem_, &why);
    switch (s.kind) {
        case SehStep::Kind::None:
            return Pump::NotHandled;
        case SehStep::Kind::CallHandler:
            // 合成 handler 调用也是一帧（它的 `ret N` 会正常弹）。`step` 已写好 eip / esp。
            cpu.noteInsn(s.handler_ea, "[seh]");
            return Pump::Handled;
        case SehStep::Kind::Transfer:
            // ★ 跨宿主 guest 回调帧 ⇒ 响亮停（真机上异常会穿过宿主 C++ 栈 = UB）。
            if (seh_guest_boundary_ != 0 && s.esp >= seh_guest_boundary_) {
                char buf[320];
                std::snprintf(buf, sizeof(buf),
                              "winmm: guest 异常要展开跨过宿主 guest 回调帧（落地 esp=0x%08X >= 回调帧"
                              "返回槽 0x%08X）⇒ 本线不支持",
                              s.esp, seh_guest_boundary_);
                if (err != nullptr) *err = buf;
                ctx_->seh().reset();
                seh_guest_boundary_ = 0;
                cpu.running = false;
                return Pump::Stop;
            }
            cpu.noteInsn(s.eip, "[seh]");
            return Pump::Handled;
        case SehStep::Kind::Stop:
            if (err != nullptr) *err = why.empty() ? "winmm: SEH 派发失败（无 detail）" : why;
            seh_guest_boundary_ = 0;
            // ★ 必须自己写 `cpu.running = false`（`step` 只给 Kind；主循环的 `pumpSeh` 也是这么做的）。
            cpu.running = false;
            return Pump::Stop;
    }
    return Pump::NotHandled;
}

bool AotWinmmRunner::run(const WinmmTimerFire& fire, WinmmRunStats* stats, std::string* err) {
    if (!bound_ || !captured_ || ctx_ == nullptr || !ctx_->prepared() || mem_ == nullptr ||
        shims_ == nullptr) {
        if (err != nullptr) *err = "winmm: runner 未装配 / 上下文未 prepare";
        return false;
    }
    X86& cpu = ctx_->cpu();
    // ★ P2b-5：本线程的 HostCtx 是**第三份上下文**（主派发循环 / audio feeder / winmm 服务线程各一份）。
    //   `state` 在 +0、`cpu` 由生成物入口的 `@lift_proto_host` 设；这里只登记 role。
    proto::setHostCtxRole(proto::HostCtxRole::Winmm);
    // 每次回调先把运行状态机复位（不清已提交的页 / TEB / 栈）。
    ctx_->resetRun();
    if (!ctx_->beginFrame(fire, kTimerCallbackReturnEa, err)) return false;

    // ★ guest fault 现场：**每次回调登记一次**（不是每块），收口清除。
    //   本线程的 `%st` 由生成物入口从 `%cpu` 派生（P1a）⇒ `cpu` 就是活现场，与主循环同一形状
    //   （`regs = nullptr` + `regs_aliased_cpu = true`）。
    std::uint32_t ea = cpu.eip;
    const std::uint32_t stub_page = shims_->stubPage();
    const std::uint32_t stub_span = shims_->stubSlots() * 4u;
    GuestFaultSite fault_site;
    fault_site.cpu = &cpu;
    fault_site.regs = nullptr;
    fault_site.regs_aliased_cpu = true;
    fault_site.block_ea = &ea;
    fault_site.stub_page = stub_page;
    fault_site.stub_span = stub_span;
    setGuestFaultSite(fault_site);

    // ★ 本线程那份 `DispatchStats` 的引用在循环外取一次（与主循环同一口径）。
    DispatchStats& dispatch_stats = dispatchStatsRef();
    bool ok = true;
    for (;;) {
        // ★ 返回哨兵：**必须在桩页判定 / 查表之前**（它不在桩页内，也不在派发表里）。
        if (ea == kTimerCallbackReturnEa) break;
        if (!cpu.running) {
            if (err != nullptr)
                *err = cpu.stop_why != nullptr ? cpu.stop_why : "winmm: guest 主动停止";
            ok = false;
            break;
        }
        cpu.eip = ea;  // 诊断面 / `lift_shim_id` 的 `cpu.eip = stub_ea` 口径
        // ---- ① 嵌套 guest 回调的续延点（`guest_call.h`；与主循环同形）----
        if (ea == GuestCallStack::kContinuationEa) {
            const Pump p = pumpContinuation(err);
            if (p == Pump::Stop) {
                ok = false;
                break;
            }
            ea = cpu.eip;
            continue;
        }
        // ---- ③ SEH / C++ EH 派发（**必须在查表之前**：合成 EA 不在派发表里）----
        if (ctx_->seh().busy()) {
            const Pump p = pumpSeh(err);
            if (p == Pump::Stop) {
                ok = false;
                break;
            }
            if (p == Pump::Handled) {
                ea = cpu.eip;
                continue;
            }
            // `NotHandled`：没有待办（或 handler 正在跑）⇒ 照常分派当前 EA（与主循环同形）。
        }
        // ---- 分派：桩 EA → `lift_shim_id`；否则派发表 → `lift_cc_<根>`；都不是 ⇒ 响亮停 ----
        std::uint32_t next = 0;
        const std::uint32_t stub_off = ea - stub_page;  // 无符号：ea < page ⇒ 巨大值 ⇒ 页外
        if (stub_off < stub_span) {
            const ShimDef* def = shims_->byStubEa(ea);
            if (def == nullptr) {
                if (err != nullptr) *err = "winmm: 桩 EA 不在 shim 注册表里";
                cpu.running = false;
                cpu.stop_why = "winmm: 桩 EA 不在 shim 注册表里";
                ok = false;
                break;
            }
            // ★ 用已解析的 id（`lift_shim_id` 在 `id_plus_one != 0` 时**不查**注册表；
            //   第二上下文也没有块缓存可查 —— 那个字段已于 2026-12-10 删除）。
            next = lift_shim_id(def->id + 1u, ea, &cpu);
        } else {
            // ★ `lookup`（取统计），不是 `lookupUncounted`：设计 §2.1 的"table : 含 winmm"才是
            //   真合并。green run 里不会 miss ⇒ 主线程的 `table misses` 指纹不受影响。
            const LiftFn fn = lookup(ea, dispatch_stats, nullptr);
            if (fn == nullptr) {
                char buf[160];
                std::snprintf(buf, sizeof(buf),
                              "winmm: EA %08X 既不在派发表里，也不是 shim 桩 EA", ea);
                if (err != nullptr) *err = buf;
                cpu.running = false;
                cpu.stop_why = "winmm: EA 不在派发表里";
                ok = false;
                break;
            }
            // ★ P1a：`LiftFn` 只有 `(cpu, mem, ea)`（`%st` 由入口从 `%cpu` 派生）。
            next = fn(&cpu, mem_->host(0), ea);
        }
        if (next == ::kLiftHalt) {
            // 生成物的停机出口（`lift_one` 的 false / `lift_stop`）：`cpu.running` / `stop_why`
            // 已由那条路径写好 ⇒ 原样交出去。
            if (err != nullptr)
                *err = cpu.stop_why != nullptr ? cpu.stop_why : "winmm: lifted 停机出口";
            ok = false;
            break;
        }
        if (!cpu.running) {
            if (err != nullptr)
                *err = cpu.stop_why != nullptr ? cpu.stop_why : "winmm: guest 主动停止";
            ok = false;
            break;
        }
        ea = next;
    }

    // ★ fault 现场在这条线程上失效（`ea` 是栈上局部变量）⇒ 先摘掉。
    clearGuestFaultSite();
    // ★ 收口：`esp == winmm_stack_top` 才说明 `retn 14h` 弹齐了（失败时保留原错误，不覆盖）。
    if (ok && !ctx_->endFrame(err)) ok = false;
    // ★ 派发统计：本线程 `DispatchStats` 拷进出参后清账（只清本线程的 `thread_local`）。
    if (stats != nullptr) {
        const DispatchStats d = dispatchStats();
        stats->lookups = d.lookups;
        stats->hits = d.hits;
        stats->misses = d.misses;
        stats->lift_dyn_lookups = d.lift_dyn_lookups;
        stats->lift_dyn_misses = d.lift_dyn_misses;
        stats->max_probes = d.max_probes;
    }
    resetDispatchStats();
    return ok;
}

}  // namespace aot
}  // namespace lift
