// emulator-lift · Shape A / T2b：**AOT 执行循环**（`AotHost::run`；**没有块边界宿主事件泵**）
//
// ★ 复刻范围 = T2 §1.4 的**五件 guest 语义**（⛔ 不复刻 profiler / trace / watch / 块计时；
//   `guestToken()` 只接了每轮 `arm`/`disarm` + Phase-0 读数，**没有**每块持令牌 —— 见下面"已知偏差"）：
//   ① `eip → 派发表项`（lifted）、`eip → lift_shim`（shim 桩）、两者都不是 ⇒ **响亮停**；
//   ② 三个合成 EA（`0x7FFEF008` 续延 / `0x7FFEF004` 定时器返回 / SEH 派发）+ 块边界定时器触发；
//   ③ 按**与解释器同一张表**（T2 §2.2）归类停因；
//   ④ `insns` 由 `lift_tick` 记账（`X86::insns`，与解释器同一份语义；D2）；
//   ⑤ 时钟 = **墙钟**（`Clock` 唯一档；⛔ 没有虚拟时钟 / `--real-time` 开关）。
//   ★ 另有两条**默认档就改写 guest 状态**的 EA 钩子（T2 §1.2 #14）：`0x4BA718` 把 EAX 置 0
//     （`--accept-recovery-dialog` 的默认"绕过"）—— 不实现它 boot 会弹 MessageBoxA 并挂住。
//
// ★ 与解释器的**已知偏差**（都记在这里，⛔ 不装作没有）：
//   · `--present` 只有 headless（presenter 没有 sink，`gpuRaster()` = nullptr）；
//   · 没有 profiler / 影子栈 / 输入脚本 / 交互图 / 声音语义 —— 它们默认全关，
//     本来就是宿主控制面（T2 §7.4）；
//   · `guestToken()` 只有**每轮一次** `arm` / `disarm`（`AotHost::run`）与摘要读数；解释器那种
//     "每块 `GuestToken::Guard`"**没有**复刻 ⇒ 块边界上的宿主续延（如 `EnumFontFamiliesExA` 的
//     free）在令牌外碰 guest 堆，会记进 `violations`（`REQ-01M7SAHRTGZ760B35CQXASXT0R`，未修）；
//   · 边界→`cpu.eip` 的"块缓存"这一层不存在：EA 要么在派发表里、要么是 shim 桩，否则响亮停
//     （D10 P4：⛔ 不设"返回哨兵 = 结束"的约定）；
//   · **宿主事件泵只在 Present / 消息读点**（设计 v2 §4.1）：块边界不再泵 SDL 事件 ⇒ 关窗 / ESC /
//     OS 输入的响应上界变成"下一次 Present 或下一次 Peek/Get/Wait 命中限频"。既不 Present 也不读
//     消息的长帧**没有上界**（boot→TITLE 单帧 ~7.3e8 条指令）——这是设计 §4.2 显式接受的代价。
//     ⛔ 不要为"窗口假死"把泵加回块边界：`tools/test/aot-boundary-shape.test.mjs` 钉住它。
// ★ 本文件的诊断开关读 getenv（`LIFT_AOT_SHIM_TRACE`）；MSVC 口径里那是 deprecated 警告，不是问题。
#include "aot/aot_host.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "aot/aot_dispatch.h"
#include "aot/call_diag.h"    // 临时诊断：`LIFT_CALL_DIAG=1`（缺省零输出 / 每派发一次表查找判定）
#include "aot/memcpy_diag.h"  // 临时诊断：`LIFT_MEMCPY_DIAG=1`（缺省零输出 / 每派发一次 bool）
#include "runtime/lift_instrument.h"  // `LIFT_INSTRUMENT`：每派发 / 每 shim 仪器的编译期门
#include "runtime/lift_intrinsics.h"  // `--no-intrinsics`（只关闸门；A/B 与诊断）
#include "runtime/shim_clock_fast.h"  // M2′：trampoline shim 分支的 ClockMs 快路径（判据 + 执行叶子）
#include "runtime/shim_peek_fast.h"  // M4：trampoline shim 分支的 PeekMessageA 直呼快路径
#include "runtime/log.h"       // `--log-level`（缺省 warn）：闸 `probe` 这类启动细节
#include "runtime/control.h"  // Control（PIMPL 门面：⛔ 不含 beast / nlohmann / guest 头）
#include "runtime/fault_state.h"  // guest fault 现场（AOT 没有 Machine；只登记 / 清除，零周期输出）
#include "runtime/guest_token.h"  // Phase-0 的 `arm()`（与解释器 `Machine::run` 同一个单例）
#include "runtime/host_stop.h"  // `kPresenterWindowClosedWhy` / 收口对 `host_stop_reason` 的识别
#include "shims/kernel32_file.h"  // `vfsTimingFrameBoundary`（`LIFT_VFS_TIMING=1` 的帧边界；缺省 no-op）

namespace lift {
namespace aot {
namespace {

// ★ `--accept-recovery-dialog` 的默认"绕过"判定点（真源 `machine.cpp:47` 的 `kRecoveryCheckEa`）。
//   它是 `sub_454730` 的返回地址（块起点）：EAX = "$$AGE.TMP 能不能打开" ⇒ 置 0 = "打不开" = 上次
//   正常结束 ⇒ `cmp eax,1` 为假 ⇒ 走 0x4BA856 干净返回，**永不到 0x4BA825 的 MessageBoxA**。
//   ★ 常量在 `aot/aot_hook_ea.h`（**唯一一份**：S7 之后生成器也读它，保证这个 EA 留在派发边界上）。
//   ★ 这个常量**只对 D1 pin 住的那一份 exe** 成立 —— 换 exe 会在 `loadImage` 就被 pin 拦下。

// 每 4096 条查一次墙钟（与解释器 `machine.cpp` 同粒度）。
constexpr std::uint64_t kCheckStride = 4096u;

#if defined(LIFT_AOT_HOST_DEPTH_GUARD) && LIFT_AOT_HOST_DEPTH_GUARD
// ★ I6（宿主 call 深度守卫）的**缺省上限**（字节；`LIFT_AOT_HOST_DEPTH_LIMIT` 覆盖，0 = 关）。
//   取值依据（⛔ 不是拍的）：mac 主线程栈 8 MiB、win32 的 `emulator-lift-aot` 链接 `/STACK:33554432`；
//   实测最大深度（REIGN ④/⑤ 窗口 + FELLOW 六窗口）见 `.tmp/aot-gpr-ssa/contagion-report.md`。
//   1 MiB = 实测最大值的 ~10×（保守但足够大）：既不误伤真实链路，又远在栈容量之内 ⇒ 越限时
//   **先于**宿主栈溢出触发，还留出 `_Exit` 之前的余量。
constexpr std::uint64_t kDefaultHostCallDepthBytes = 1u << 20;
#endif  // LIFT_AOT_HOST_DEPTH_GUARD

// ★ S7（D53）：生成代码的 `lift_dyn` 用的派发表查找 —— 与 trampoline 走的是**同一张表**
//   （同一个 `aot_dispatch.cpp` 的哈希槽数组，⛔ 不另建第二份），但**不记 trampoline 的派发账**：
//   那是"尾调用进目标"的一次查找，不是一次派发（见 `lookupUncounted` 的注释）。
LiftFn lookupForLiftDyn(std::uint32_t ea) { return lookupUncounted(ea); }

// ★ 定时器泵的"没有到期项"哨兵（见下面 ⑤ 的节流）：`due_100ns` 是不可能取到的最大值。
constexpr std::uint64_t kNoTimerDue = ~std::uint64_t{0};

// ★ 诊断开关（**默认关、零成本**；存在即开，与 `LIFT_FRAME_TRACE` 同口径）：
//   `LIFT_AOT_SHIM_TRACE=1` ⇒ 每次走 `lift_shim` 打一行 `[aot-shim] …`（module!name / 桩 EA / insns）。
//   为什么需要它：与解释器臂的 `--trace-shims` **同一种行**，两条臂的 shim 序列可以直接对齐
//   ⇒ "在哪一次导入调用上分叉"是**读数**，不是猜。
bool shimTraceOn() {
    static const bool on = std::getenv("LIFT_AOT_SHIM_TRACE") != nullptr;
    return on;
}

}  // namespace

// =====================================================================================
// 停因名字 / ok 口径（对照 `machine.h:46-82` 的 `StopReason` + `machine.cpp:82-107` 的名字表）
// =====================================================================================
const char* aotStopName(AotStop r) {
    switch (r) {
        case AotStop::None: return "none";
        case AotStop::Stopped: return "stopped";
        case AotStop::MaxInsns: return "max-insns";
        case AotStop::UntilEa: return "until-ea";
        case AotStop::TimeLimit: return "time-limit";
        case AotStop::PluginExit: return "plugin-exit";
        case AotStop::Unimplemented: return "unimplemented";
        case AotStop::DecodeError: return "decode-error";
        case AotStop::NoCode: return "no-code";
        case AotStop::ResourceExhausted: return "resource-exhausted";
        case AotStop::Trap: return "unimplemented-slot";
        case AotStop::UnhandledException: return "unhandled-exception";
        case AotStop::NonContinuableException: return "noncontinuable-exception";
    }
    return "?";
}

bool aotStopOk(AotStop r) {
    // 与 `machine.h:147-149` 的 `RunResult::ok()` 同一组（本臂没有 FirstShim）。
    // ★ `PluginExit` **不在这里**：它的 verdict 由 `AotRunResult::ok()` 按 `plugin_exit_code` 判
    //   （`exit(0)` 正常 / `exit(n≠0)` 非正常）⇒ ⛔ 不要把它加成“恒正常”。
    return r == AotStop::UntilEa || r == AotStop::MaxInsns || r == AotStop::Stopped ||
           r == AotStop::TimeLimit;
}

AotStop AotHost::hostStopReason(const X86& cpu) {
    // 判据的真源是 `machine.cpp:75-80`（那份在匿名 namespace 里，跨 TU 拿不到）⇒ 抄**判据**：
    // ① ResourceExhausted = 我方 arena / guest 堆不够；② Trap = 已注册的槽 / 形态没实现；
    // ③ 其余（None）= 实现里主动停 ⇒ Stopped（**正常结局**）。
    if (cpu.stop_kind == HostStopKind::ResourceExhausted) return AotStop::ResourceExhausted;
    if (cpu.stop_kind == HostStopKind::Trap) return AotStop::Trap;
    return AotStop::Stopped;
}

// =====================================================================================
// 宿主置停的归类（shim 路径）
// =====================================================================================
void AotHost::classifyShimStop(std::uint32_t def_id_plus_one, AotRunResult& r) {
    // ★ 真源 `machine.cpp:1651-1675`。三种"停"要分清，顺序固定：
    //   ① 注册表里没有 fn（或桩 EA 根本不在注册表里）= 缺口（Unimplemented，红）；
    //   ② 有 fn + 宿主停机种类非 None = 不是正常结局（Trap / ResourceExhausted）；
    //   ③ 有 fn + 种类 None = 实现里主动停（ExitProcess / --max-frames / 影片放完 …）⇒ Stopped（正常）。
    //   ⚠ `had_impl` 对 ② 与 ③ **都是真** —— 这就是要 `X86::stop_kind` 的原因。
    //   ★ 按 **id** 重新解析（⛔ 不用调用前那个指针：`lift_shim` 里可能 addRuntime 扩容）。
    const ShimDef* def = def_id_plus_one != 0u ? shims_.byId(def_id_plus_one - 1u) : nullptr;
    if (def == nullptr) {
        // `lift_shim` 在"桩 EA 不在注册表"时会走 `trapUnimplemented`（置 Trap + stop_why）。
        r.reason = hostStopReason(cpu_);
        r.detail = cpu_.stop_why != nullptr
                       ? std::string(cpu_.stop_why) + "（桩 EA 不在 shim 注册表里）"
                       : std::string("桩 EA 不在 shim 注册表里（stop_why 为空）");
        return;
    }
    const bool had_impl = def->fn != nullptr;
    if (!had_impl) {
        r.reason = AotStop::Unimplemented;
        r.detail = std::string("未实现的导入 ") + def->module + "!" + def->name;
        return;
    }
    r.reason = hostStopReason(cpu_);
    r.detail = cpu_.stop_why != nullptr
                   ? std::string(cpu_.stop_why) + "（shim " + def->module + "!" + def->name + "）"
                   : std::string("shim 主动结束运行：") + def->module + "!" + def->name;
}

// =====================================================================================
// 块边界的三个合成 EA
// =====================================================================================
AotHost::Pump AotHost::pumpSyntheticEas(AotRunResult& r) {
    // ---- ① 嵌套 guest 回调的续延点（`guest_call.h`；真源 `machine.cpp:1301-1321`）----
    if (cpu_.eip == GuestCallStack::kContinuationEa) {
        std::string call_err;
        ++callResumes_;
        if (!calls_.resume(cpu_, &call_err)) {
            r.reason = AotStop::Unimplemented;
            r.detail = call_err.empty() ? std::string("guest 回调续延失败") : call_err;
            return Pump::Stop;
        }
        // 音频 feeder 借用过 `[esp]` 的旧痕迹已在 fill 收尾里还回（⛔ 现在没有主线程泵）。
        // 续延里也可能**主动结束运行**（例如影片停机链）：那时 `while (running)` 会直接退出，
        // 不给原因就成了静默缝 ⇒ 这里补 StopReason::Stopped（与解释器同口径）。
        if (!cpu_.running) {
            r.reason = AotStop::Stopped;
            r.detail = cpu_.stop_why != nullptr ? cpu_.stop_why : "guest 调用续延里主动结束运行";
            return Pump::Stop;
        }
        return Pump::Handled;
    }

    // ---- ② winmm 定时器回调的返回点（`x86.h:98`；真源 `machine.cpp:1322-1345`）----
    if (cpu_.eip == kTimerCallbackReturnEa) {
        if (!cpu_.shim.timer_firing) {
            r.reason = AotStop::Unimplemented;
            r.detail = "定时器续延点被调到，但没有正在跑的定时器回调";
            return Pump::Stop;
        }
        cpu_.esp() = cpu_.shim.timer_saved_esp;
        cpu_.eip = cpu_.shim.timer_resume_ea;
        // ★ 整份通用寄存器都要还回去：真机上回调在另一个线程，被打断线程的寄存器组由 OS 保住。
        //   只还 EIP/ESP 的话，回调随手改掉的 EAX/ECX/EDX 会漏进被插入点的后续指令。
        const TimerSavedRegs& sr = cpu_.shim.timer_saved_regs;
        cpu_.eax() = sr.eax;
        cpu_.ebx() = sr.ebx;
        cpu_.ecx() = sr.ecx;
        cpu_.edx() = sr.edx;
        cpu_.esi() = sr.esi;
        cpu_.edi() = sr.edi;
        cpu_.ebp() = sr.ebp;
        cpu_.eflags = sr.eflags;
        cpu_.shim.timer_firing = false;
        return Pump::Handled;
    }

    // ---- ③ SEH / C++ EH 派发（**只在块边界推进**；真源 `machine.cpp:1346-1355`）----
    if (seh_.busy()) return pumpSeh(r);

    return Pump::NotHandled;
}

AotHost::Pump AotHost::pumpSeh(AotRunResult& r) {
    // ★ 拆自 `Machine::pumpSeh`（`machine.cpp:2208-2280`）；去掉的部分只有影子栈（profiler）。
    //   handler 的合成返回点（`kSehHandlerReturnEa`）不是可解码地址 ⇒ 本泵必须在"派发表查找"之前，
    //   否则"异常没人接"会被误报成"EA 不在表里"。
    if (cpu_.eip == kSehDispatchEa) {
        seh_.setDispatchPending(false);
        // ★ "展开不许跨过宿主 guest 回调帧"的判据（真机上是 UB）。0 = 不在任何回调里。
        seh_guest_boundary_ = 0;
        const std::uint32_t stack_top = setup_.stack_top != 0 ? setup_.stack_top : layout_.stack_top;
        if (calls_.active()) {
            // 从当前 esp 往上找最内层回调帧：`GuestCallStack::start()` 在那一格写 `kContinuationEa`。
            for (std::uint32_t ea = cpu_.esp(); ea + 4u <= stack_top; ea += 4u) {
                if (mem_.rd32(ea) == GuestCallStack::kContinuationEa) {
                    seh_guest_boundary_ = ea;
                    break;
                }
            }
            if (seh_guest_boundary_ == 0) {
                r.reason = AotStop::UnhandledException;
                r.detail = std::string("guest 异常发生在 GuestCallStack 回调里，但栈上找不到回调帧的"
                                       "返回槽（") +
                           (calls_.currentApi() ? calls_.currentApi() : "?") +
                           "）⇒ 无法证明展开不跨宿主帧 ⇒ 本线不支持";
                seh_.reset();
                cpu_.running = false;
                return Pump::Stop;
            }
        } else if (cpu_.shim.timer_firing) {
            // `fireDueTimer` 的帧：`[timer_saved_esp-24] = kTimerCallbackReturnEa`（5 参 + 返回地址）。
            seh_guest_boundary_ = cpu_.shim.timer_saved_esp - 24u;
        }
    }
    std::string why;
    const SehStep s = seh_.step(cpu_, mem_, &why);
    switch (s.kind) {
        case SehStep::Kind::None:
            return Pump::NotHandled;
        case SehStep::Kind::CallHandler:
            // 合成 handler 调用也是一帧（它的 `ret N` 会正常弹）。`step` 已写好 eip / esp。
            cpu_.noteInsn(s.handler_ea, "[seh]");
            return Pump::Handled;
        case SehStep::Kind::Transfer:
            // ★ 跨宿主 guest 回调帧 ⇒ 响亮停（真机上异常会穿过宿主 C++ 栈 = UB）。
            if (seh_guest_boundary_ != 0 && s.esp >= seh_guest_boundary_) {
                char buf[320];
                std::snprintf(buf, sizeof(buf),
                              "guest 异常要展开跨过宿主 guest 回调帧（落地 esp=0x%08X >= 回调帧返回槽 "
                              "0x%08X；%s）⇒ 本线不支持（⛔ 不静默清栈继续跑）",
                              s.esp, seh_guest_boundary_,
                              calls_.active() ? "GuestCallStack" : "winmm 定时器回调");
                r.reason = AotStop::UnhandledException;
                r.detail = buf;
                seh_.reset();
                seh_guest_boundary_ = 0;
                cpu_.running = false;
                return Pump::Stop;
            }
            cpu_.noteInsn(s.eip, "[seh]");
            return Pump::Handled;
        case SehStep::Kind::Stop:
            r.reason = s.noncontinuable_violation ? AotStop::NonContinuableException
                                                  : AotStop::UnhandledException;
            r.detail = why.empty() ? std::string("SEH 派发失败（无 detail）") : why;
            seh_guest_boundary_ = 0;
            cpu_.running = false;
            return Pump::Stop;
    }
    return Pump::NotHandled;
}

bool AotHost::fireDueTimer(AotRunResult& r) {
    // ★ 拆自 `Machine::fireDueTimer`（`machine.cpp:2140-2199`）：协作式定时器，**只在块边界**触发。
    //   到期判定用 `clock_`（D2b：wall clock）⇒ 与解释器同一份时钟语义。
    const std::uint64_t now = clock_.now100ns();
    std::vector<GuestTimer>& timers = cpu_.shim.timers;
    std::size_t best = timers.size();
    for (std::size_t i = 0; i < timers.size(); ++i) {
        if (timers[i].due_100ns > now) continue;
        // 确定性：同刻到期时取 id 最小的（⛔ 不依赖 vector 的插入顺序）
        if (best == timers.size() || timers[i].due_100ns < timers[best].due_100ns ||
            (timers[i].due_100ns == timers[best].due_100ns && timers[i].id < timers[best].id)) {
            best = i;
        }
    }
    if (best == timers.size()) return false;

    const GuestTimer t = timers[best];
    if (t.oneshot) {
        timers.erase(timers.begin() + static_cast<std::ptrdiff_t>(best));
    } else {
        // 周期定时器先续约（回调里 timeKillEvent 仍能按 id 杀掉它）
        timers[best].due_100ns += static_cast<std::uint64_t>(t.period_ms) * 10000ull;
    }
    if (t.callback == 0) {
        // ★ 节流到第一次（照 `present.cpp:43` 的 `[present] sink 失败`）：周期定时器的回调为 NULL 时
        //   每次到期都会走到这里 ⇒ 不节流就是"一行/到期"。丢弃语义不变（⛔ 只是不再刷屏）。
        if (!timer_null_warned_) {
            timer_null_warned_ = true;
            std::fprintf(stderr, "[aot] 定时器 %u 的回调为 NULL ⇒ 丢弃\n", t.id);
        }
        return false;
    }
    // 回调帧：TimeProc(uID, uMsg, dwUser, dw1, dw2)（stdcall，5 个参数 = 20 字节 + 返回地址）
    constexpr std::uint32_t kFrame = 4u + 5u * 4u;
    const std::uint32_t base = cpu_.esp();
    if (base < kFrame || !mem_.committed(base - kFrame, kFrame)) {
        r.reason = AotStop::Unimplemented;
        r.detail = "guest 栈不够铺定时器回调帧（esp=" + std::to_string(base) + "）";
        return false;
    }
    cpu_.shim.timer_resume_ea = cpu_.eip;
    cpu_.shim.timer_saved_esp = base;
    cpu_.shim.timer_firing = true;
    cpu_.shim.timer_firing_id = t.id;
    {
        TimerSavedRegs& sr = cpu_.shim.timer_saved_regs;
        sr.eax = cpu_.eax();
        sr.ebx = cpu_.ebx();
        sr.ecx = cpu_.ecx();
        sr.edx = cpu_.edx();
        sr.esi = cpu_.esi();
        sr.edi = cpu_.edi();
        sr.ebp = cpu_.ebp();
        sr.eflags = cpu_.eflags;
    }
    cpu_.esp() = base - kFrame;
    mem_.wr32(base - 24u, kTimerCallbackReturnEa);
    mem_.wr32(base - 20u, t.id);
    mem_.wr32(base - 16u, 0u);  // uMsg（文档：保留，不用）
    mem_.wr32(base - 12u, t.user);
    mem_.wr32(base - 8u, 0u);   // dw1（保留）
    mem_.wr32(base - 4u, 0u);   // dw2（保留）
    cpu_.eip = t.callback;
    ++timerFires_;
    return true;
}

// =====================================================================================
// 执行循环
// =====================================================================================
AotRunResult AotHost::run(const AotRunOptions& opts) {
    AotRunResult r;
    // ★ S7（D53）：给生成代码的 `lift_dyn` 装上**唯一的派发表查找**（`aot/aot_dispatch.h` 的
    //   `lookup` = 与 trampoline 同一张表）⇒ 间接 `jmp` / `call reg|mem` 的尾调用能路由到目标。
    //   缺省 `nullptr` 时 `lift_dyn` 会**响亮停**（⛔ 不静默）；这里装上之后才允许跑生成代码。
    lift::liftDynLookup = &lookupForLiftDyn;
    if (!prepared_) {
        r.reason = AotStop::NoCode;
        r.detail = "AotHost 还没 prepare（没有 guest 进程结构 / shim 桩）⇒ 不能执行";
        return r;
    }
    if (!generatedPresent()) {
        // ★ 响亮：**不许**把"没有生成物"静默跑成空壳（构建期缺 clang / 执行源 / closure.txt）。
        r.reason = AotStop::NoCode;
        r.detail = "没有生成物（构建期缺 clang / 执行源 / closure.txt）⇒ 派发表为空，无法执行任何 guest 指令";
        return r;
    }
    // ★ Phase-0 令牌读数（REQ-01M75WWEDC20GEH7QVSHPHH4GP）：与解释器 `machine.cpp:957` **同口径**，
    //   **每轮一次**。`arm()` 自己清上一轮的账，并把 `LIFT_AUDIO_TRACE` 或上 `opts.profile`（唯一读点）。
    //   ⇒ 缺省档（不给 `--profile`、不设该 env）`phase0_enabled_` 仍是 false：热路径只多一次 bool 读、
    //   不读时钟，摘要一行不加（默认档 stdout 逐字不变）。
    //   ★ 之前**只有** `Machine::run` 调它 ⇒ AOT 臂的 `tokenhold/holdhist/waithist/shimmax` 永远是 0/不打印；
    //     而音频 feeder 只在 AOT 上跑，那正是要量的地方。
    guestToken().arm(opts.profile);
    // ★ 派发表**预热**：音频真 feeder 线程（`--audio sdl` + 墙钟）会在自己的线程上查找派发表
    //   （`src/aot/aot_feeder.cpp`）⇒ 把"第一次摊表"钉在**起线程之前**，不依赖"主线程恰好先查过一次"
    //   的时序（摊表本身已 `std::call_once`，这里只是把 happens-before 提前）。⛔ 不写任何计数。
    ensureDispatchTable();

    // ★ winmm（P4 · C-1；设计 v2 §1.6）：
    //   ① 拍主 cpu 快照给 `WinmmContext` 的懒装配。**必须在 `audio_.begin()` 之前** —— begin()
    //      之后 feeder 线程就可能跑 guest 并 arm 第一个定时器，那时再读 `cpu_` 就是数据竞争
    //      （首次 arm 可能来自 feeder 线程；C0-1）。快照在 `AotHost::prepare()` / `loadAgercModule`
    //      之后（run 的前置已经保证）。
    //   ② 复位服务：`stop()` 会把 `stopping_` 置 sticky ⇒ 不复位的话第二轮 run 的第一个
    //      `timeSetEvent` 静默拿 0。★ 也必须在 `begin()` **之前**：feeder 在 begin() 里就可能
    //      登记第一个定时器，放在之后会把它刚登记的项清掉（静默丢一个定时器）。
    winmm_runner_.captureMainCpu(cpu_);
    winmm_.reset();

    // ★ **S2 生命周期 · begin**（与解释器 `machine.cpp:1056-1062` 同口径）：打开 SDL 设备 / dump 文件；
    //   失败**只降级，不阻止 boot**（与解释器一致：`begin` 失败只打一行 stderr）。
    //   ★ 位置 = 生成物检查**之后**：没有可执行的东西就不该占设备 / 建 WAV。
    //   ★ 缺省档（`--audio off`）时 `begin()` 立刻返回 true，不开设备、不建文件、不打任何输出
    //     ⇒ 默认档逐字不变。★ 与 `end()` **成对**：本函数从这里到最后只有一个出口。
    {
        std::string audio_err;
        if (!audio_.begin(&audio_err) && !audio_err.empty()) {
            std::fprintf(stderr, "[audio] begin 失败：%s\n", audio_err.c_str());
        }
    }

    // ---- 每轮开头（只留 guest 语义那几条；真源 `machine.cpp:943-1094`）----
    windows_.setOwnerThread(std::this_thread::get_id());
    seh_.reset();  // ★ 状态机**跨块存活、只跨 run 清**（machine.cpp:1007）
    calls_.reset();  // 与 seh 同口径：一次 run 的嵌套回调状态不跨 run
    cpu_.running = true;
    cpu_.stop_kind = HostStopKind::None;  // ★ 按轮重置（machine.cpp:1094）
    // ★ 宿主 stop 的**控制层原因**同样按轮重置：同一台 `AotHost` 可以跑多轮（见本函数
    //   `run()` 可重入的注释）⇒ 上一轮的 `"window-closed"` 不许漏进这一轮的收口。
    cpu_.host_stop_reason = nullptr;
#if defined(LIFT_AOT_HOST_DEPTH_GUARD) && LIFT_AOT_HOST_DEPTH_GUARD
    // ★ I6：**先清**宿主 call 深度守卫（下一行的 `audio_.begin()` 会把 `cpu_` 整份拷给 feeder 的
    //   `audio_cpu_`；带上一轮装好的 `limit_addr` 过去 ⇒ feeder 那条**自己的**宿主栈会被误判越限）。
    //   真正的安装在本函数后面（`audio_.begin()` **之后**）；清零本身零成本。
    cpu_.host_call_depth = lift::HostCallDepth{};
#endif
    control_stop_ = false;               // 控制层的置停标志也是**按轮**的事实（不跨 run）
    cpu_.shim.max_frames = opts.max_frames;
    // ★ 时钟 = 墙钟（`Clock` 只有这一个档；⛔ 没有 `--clock=` 开关）。
    resetDispatchStats();
    // ★ 构建期库内建（v1：`_memcpy`）的运行期闸门开关：**只改闸门的答案**（缺省开）。
    //   IR 形状是构建期决定的；`--no-intrinsics` 让闸门返回 false ⇒ 回退原 lifted 函数体。
    lift::setIntrinsicsEnabled(!opts.no_intrinsics);
    lift::resetIntrinsicCounters();
    // ★ direct-clock（2026-11-30）：运行期开关的**唯一写点**（与 `liftShimImportOff` 同口径）。
    //   · `--no-clock-direct`（同一二进制 A/B）或 `--no-shim-clock-fast`（快叶子被关 ⇒ direct 无意义）
    //     ⇒ helper 在 gate 命中后返回 stub，走 trampoline 的 M2′ / 原路；
    //   · `LIFT_AOT_SHIM_TRACE` 的 static bool 抄一份给 helper（`runtime` 库不能反向依赖这里）
    //     ⇒ trace 时返回 stub，`[aot-shim]` 行照旧。
    lift::liftClockDirectOff = opts.no_clock_direct || opts.no_shim_clock_fast;
    // ★ Peek direct（2026-11-30）：同一条口径（`--no-shim-direct` 或 `--no-shim-peek-fast` ⇒
    //   helper 在 gate 命中后返回 stub，走 trampoline 的 M4 / 原路）。唯一写点。
    lift::liftShimDirectOff = opts.no_shim_direct || opts.no_shim_peek_fast;
    // ★ OFF 档没有 trace 消费者（`[aot-shim]` 整段编译期消失）⇒ 连 env 读都省掉。
    lift::liftAotShimTrace = lift::kInstrument && shimTraceOn();
    // ★ 后置段量法（设计 §5.2）：opt-in（`--profile` 或 `LIFT_CLOCK_DIRECT_GAP=1`）。默认关 ⇒
    //   helper 只付一次 bool 判空；trampoline 的 `last != 0` 判空恒不成立。
    //   ★ 它也是每派发的仪器（块顶 C）⇒ OFF 档编译期恒 false（`--profile` 在 OFF 档已 exit 2）。
    const bool clock_gap_on =
        lift::kInstrument && (opts.profile || std::getenv("LIFT_CLOCK_DIRECT_GAP") != nullptr);
    lift::liftClockDirectGapOn.store(clock_gap_on, std::memory_order_relaxed);
    lift::liftClockDirectLastInsns.store(0, std::memory_order_relaxed);
    lift::liftClockDirectMaxGapInsns.store(0, std::memory_order_relaxed);
    lift::liftClockDirectMaxGapCount.store(0, std::memory_order_relaxed);
    // ★ 临时诊断（`LIFT_MEMCPY_DIAG=1`）：`_memcpy` 里 `0x55F2E8` 是 SSE 分支的全局开关，
    //   只读一次（缺省档 `on()==false` ⇒ 连这次读都不做）。
    const bool memcpy_diag_on = memcpy_diag::on();
    if (memcpy_diag_on && mem_.committed(0x0055F2E8u, 4u)) {
        memcpy_diag::setSseSwitch(mem_.rd32(0x0055F2E8u));
    }
    // ★ 临时诊断（`LIFT_CALL_DIAG=1`）：库函数候选的 per-function 计数。缺省档 `on()==false`
    //   ⇒ 循环里那两处 `call_diag_on && ...` 各只付一次 bool 判定，一次表查找都不做。
    const bool call_diag_on = call_diag::on();
    // ★ P2 §3.2：本线程那份 `DispatchStats` 的引用**在循环外取一次**（TLS 访问 7.18e8 次 → 1 次/轮）。
    //   `resetDispatchStats()` 刚把这个对象清过 ⇒ 取引用与清账的先后无关（同一个对象）。
    //   ⛔ 不要在循环里传 `dispatchStatsRef()`（那等于没改）；它必须活过整个循环。
    DispatchStats& dispatch_stats = dispatchStatsRef();
    timerFires_ = 0;
    callResumes_ = 0;
    timer_null_warned_ = false;  // 节流按轮重置（一次 run 最多一行）
    // ★ `--profile`（缺省关）：清空上一轮的账 + **启动时**跑一次已知长度的忙循环校准机器频率。
    //   ⛔ 关档时这一行都不执行（`beginProfile` 不被调用 ⇒ `prof_.on == false` ⇒ 采样点全是死代码分支）。
    //   ★ 代价：开档时多花 ~60 ms（校准忙循环）；它发生在 `wall_start` 之前，**不进** `run()` 的墙钟，
    //     但 `frame-ms` 的 `t_ms` 是"自进程启动" ⇒ 开档的 `t_ms` 含这 ~60 ms（读数时记住这一点）。
    if (opts.profile) {
        beginProfile();
    } else {
        // ★ 关档必须是**真的**关：摘掉 `lift_one` 的采样钩子（上一轮开过也一样）。
        stopProfile();
    }
    // ★ 窗口 profile：**按轮重置**。窗口只由配方的 `profile_begin` 开（⛔ 不跨 run、⛔ 不自动开），
    //   `lift_dyn` 的计数闸门同步关掉 —— 缺省档在 `lift_dyn` 里只付一次 bool 判断。
    win_.on = false;
    ::liftDynCountOn = false;
    // ★ `--profile-slow-frames <ms>`（缺省 0 = 关）：**按轮重置**。
    //   ⛔ `reset()` 只是清账（不取时）；`begin()` 里那一刀 `profileProcessMs()` 是**取时**，
    //   所以它只在"真的要开档"时才调 ⇒ 默认档 / 只给 `--profile` 的档连一次取时都不多做。
    //   `now_ms` / `insns` 取 run 起点：第一帧的墙钟 = "从 run 开始到第一帧 Present"。
    frame_prof_.reset();
    if (opts.profile && opts.profile_slow_frames_ms != 0) {
        frame_prof_.begin(opts.profile_slow_frames_ms, profileProcessMs(), cpu_.insns, shims_.size());
    }
    // ★ `--skip-logo`：一次性 latch 的**按轮**状态（语义 = `AotRunOptions::skip_logo`）。
    //   解释器那四个成员是 Machine 的（`machine.h:555-558`，进程只跑一轮）；本宿主的 `run()` 可以
    //   被调多次 ⇒ 在这里按轮重置，保证"同一台宿主第二轮不会假装命中过"。
    skip_logo_ = opts.skip_logo;
    skip_logo_checked_ = false;
    skip_logo_applied_ = false;
    skip_logo_object_ = 0;
    skip_logo_prior_value_ = 0;
    // ★ 逐帧 `lastHash` 读数（D）：**opt-in**（`--frame-log`；`--profile` 档顺带保留 ⇒ 存档逐字不变）。
    //   Present 只可能由**shim** 触发（生成物里没有 inline 的 `lift_shim` 调用；
    //   `rg lift_shim src/aot/lift_gen_emit.cpp` = 0）⇒ 打点在下面 shim 分支里、`lift_shim` 返回之后
    //   （在 `!cpu_.running` 之前 —— `--max-frames` 恰好在 Present 里置停时那一帧不能丢）。
    //   ★ 为什么缺省关：行数 = 帧数（300 帧 ⇒ 300 行，占默认 stdout 的 78%），而它只是**画面序列**读数；
    //     末帧 hash 另有出口（摘要 `present : … lastHash=0x…`）。
    const bool frame_log_on = opts.frame_log || prof_.on;  // ★ `|| prof_.on`：已有 profile 存档的可比面
    // ★ 逐帧 hash 的**唯一**请求口（`[present-readback]` Phase A）：`--frame-log` 与 `--profile` 都走这一条
    //   ⇒ 存档口径逐字不变（`[frame] … hash=` / profile 的 hash 仍是真的）；缺省关 ⇒ 默认档零逐帧 hash。
    //   ★ 它同时让 `wantsGuestPixels()` 为真 ⇒ 这些档的 Present 仍每帧回读（仪器档不假装"优化后"）。
    presenter_.setFrameHash(frame_log_on);
    // ★ **帧体的唯一门**（设计 §2.2）：把"有没有人要帧读数"外提成一次 bool（每 shim 一次 load+branch），
    //   帧体本身仍在 shim 分支里、仍在 `!cpu_.running` 之前（末帧读数不能丢）。
    //   ⛔ 不要把它搬到块顶（那是每派发 ×14.2 次检查 = **计数回归**，设计 §2.3）。
    //   ★ 必须含 `lift::vfsTimingOn()` / `memcpy_diag_on`：漏了它们就是**静默失效**的诊断。
    //   ★ 不含 `opts.max_frames`：§2.1 之后 --max-frames 的权威在两条 Present shim 里。
    //   ★ 存成**成员**（`frame_readout_wanted_`）而不是循环里的局部量：窗口 profile 可以由插件 /
    //     控制层在**运行中**开（`beginWindow`）⇒ 那里会把它置 true。循环里每 shim 只读这一个 bool。
    //   ★ OFF 档整段 `if constexpr` 消失（连 `vfsTimingOn()` 都不调）。
    if constexpr (lift::kInstrument) {
        const bool frame_watch = frame_log_on || prof_.on || win_.on || frame_prof_.on ||
                                 memcpy_diag_on || lift::vfsTimingOn();
        frame_readout_wanted_ = frame_watch;
    }
    // ★ shim 名字解析（`--profile-slow-frames` 的具名行用）：只在**慢帧保存时**被调（⛔ 不在热路径上）。
    //   与窗口 profile 的具名行同一份格式（`module!name`），唯一差别是这里按 id 查一次注册表。
    const ShimNameFn frame_shim_name = [this](std::uint32_t id) { return shimDisplayName(id); };
    std::uint64_t logged_frames = presenter_.frameCount();
    auto logPresentedFrames = [&]() {
        const std::uint64_t n = presenter_.frameCount();
        if (n == logged_frames) return;
        // ★ 临时诊断（`LIFT_MEMCPY_DIAG=1`）：按 Present 做帧边界，记这一帧的 `_memcpy` 量。
        //   ★ 从"每 shim 调一次"并进这里：`notePresent` 自己判 `frame_no <= last` 就 early-return
        //     ⇒ 读数逐位不变，而每 shim 少一次调用（设计 §2.2）。
        if (memcpy_diag_on) memcpy_diag::notePresent(n);
        // ★ 诊断（`LIFT_VFS_TIMING=1`）：**帧边界** —— 把这一帧里 `CreateFileA` 的分段计时收成一组。
        //   为什么在这里：shim 里读不到帧号，而"装载帧 vs 点击帧"的对比必须有帧边界；
        //   关档时它是一次静态 bool 判定（不取时、不记账）。
        lift::vfsTimingFrameBoundary(n);

        // ★ 窗口 profile 的 `present` 子桶（⊂ shim；**零额外成本** —— `presentBreakdown()` 本来
        //   就一直在计时）。⚠ 一次 shim 里多次 Present 时只有最后一帧的拆分（只增计数）。
        if (win_.on) win_.notePresent(presentBreakdown(), n - logged_frames);
        if (n == logged_frames + 1) {
            if (frame_log_on) {
                std::printf("[frame] n=%llu hash=0x%016llX\n", static_cast<unsigned long long>(n),
                            static_cast<unsigned long long>(presenter_.lastHash()));
            }
            // ★ `--profile` 的**每帧时间戳**（1 行/帧，开销 = 一次 `GetSystemTimeAsFileTime`）。
            //   `t_ms` = 自**进程启动**到该帧 present 完成的毫秒（Windows 用 `GetProcessTimes` 的
            //   creation 时间当基准，⛔ 不用"程序跑到这里"近似）；`insns` = 当时的 `cpu_.insns`。
            if (prof_.on) {
                const double t_ms = profileProcessMs();
                std::printf("frame-ms: n=%llu t_ms=%.3f insns=%llu\n", static_cast<unsigned long long>(n),
                            t_ms, static_cast<unsigned long long>(cpu_.insns));
                ++prof_.frame_lines;
                // ★ 按帧 shim 分桶：**同一把尺**（`t_ms` 的帧间差 = 该帧墙钟）⇒ 阈值与
                //   `frame-ms` 算出来的 Δt 可以直接对照。关档时只是一次 bool 判断。
                if (frame_prof_.on) {
                    frame_prof_.endFrame(n, t_ms, cpu_.insns, 1u, frame_shim_name);
                }
            }
        } else {
            // 一次 shim 里发生了多次 Present（正常是 1 次）：hash 只有最后一帧那一份，⛔ 不冒充逐帧。
            if (frame_log_on) {
                std::printf("[frame] n=%llu..%llu（一次 shim 里 %llu 次 Present）hash=0x%016llX（只有最后一帧）\n",
                            static_cast<unsigned long long>(logged_frames + 1),
                            static_cast<unsigned long long>(n),
                            static_cast<unsigned long long>(n - logged_frames),
                            static_cast<unsigned long long>(presenter_.lastHash()));
            }
            if (prof_.on) {
                // 这一格里发生了多次 Present ⇒ 只有一个时刻（它们同一趟 shim 里跑完的）。
                // ⛔ 不伪造 K 个时间戳：那会变成"看起来逐帧、其实只有一次取样"。
                const double t_ms = profileProcessMs();
                std::printf(
                    "frame-ms: n=%llu..%llu t_ms=%.3f insns=%llu（一次 shim 里 %llu 次 Present：只有最后"
                    "一个时刻）\n",
                    static_cast<unsigned long long>(logged_frames + 1),
                    static_cast<unsigned long long>(n), t_ms,
                    static_cast<unsigned long long>(cpu_.insns),
                    static_cast<unsigned long long>(n - logged_frames));
                ++prof_.frame_lines;
                // ★ 分桶同样只有这一个时刻 ⇒ 把这一格记到**最后一个帧号**上，并把 `presents`
                //   如实记成 K（打印时标出来，⛔ 不冒充"K 个独立帧"）。
                if (frame_prof_.on) {
                    frame_prof_.endFrame(n, t_ms, cpu_.insns, n - logged_frames, frame_shim_name);
                }
            }
        }
        logged_frames = n;
    };
    // ★ 控制层 **Present 闸门**（S2）：装一次，`present()` 在 sink / dump 之后回调它。
    //   位置只在 `present.cpp`（⛔ 不在这里另找时机）；没接控制层时不装 ⇒ `present()` 里一次判空。
    if (control_ != nullptr) {
        presenter_.setPresentGate(&AotHost::presentGateThunk, this);
        // ★ **冻结最后呈现帧的像素副本**（`REQ-01M7JAGEKMYWWQPMWGV01Y1FNQ`）：唯一产品调用点，
        //   与 `setPresentGate` **同处同条件**（`control_ != nullptr`）⇒ 缺省档零成本。
        //   ⛔ 不要派生自 `hasPresentGate()`（那样任何新闸门都会静默背上 3.7 MB/帧）；
        //   ⛔ `--dump-frame` 不走副本（它是"当场写"的独立对照）。
        presenter_.setFreezeFrame(true);
    }
    // ★ 起点：`cpu_.eip` 已经是 PE entry（`prepare` 设的）。★ A′ 之后 lifted 侧现场**就是** `cpu_`
    //   （`%st == liftRegsView(cpu_)`）⇒ 不再需要把任何 `LiftRegs` 抄进 `cpu_`。
    const auto wall_start = std::chrono::steady_clock::now();
    std::uint64_t next_time_check = 0;
    // ★ **AOT 产品臂不再有块边界宿主事件泵**（设计 v2 §3.1 / §4.1）：宿主事件只在
    //   Present 之后与消息读点（Peek/Wait/Get）观察；停因由 `noteHostStopIfRequested` 写进
    //   `cpu_`，收口拷进 `AotRunResult`。形状由 `tools/test/aot-boundary-shape.test.mjs` 钉住。
    // ★ 控制层**重停谓词**（`resume --for-*`）的轮询节流（与上面同一个 kCheckStride 口径）：
    //   `watching()` 是一次 atomic load；只有真的武装了谓词才读 `steady_clock` / `frameCount`。
    std::uint64_t next_control_check = 0;
    // ★ 定时器泵的节流（S2）：`steady_clock::now()` 从"每轮派发"降到"每 kCheckStride 条一次"。
    //   两次采样之间只做一次**整数比较**（缓存的"最早到期时间" vs 缓存的"上次采样时刻"）⇒
    //   绝大多数轮次连取时都不做。语义口径不变（D2b）：判定用 `clock_` 的同一份墙钟、同刻到期
    //   取 id 最小者（那是 `fireDueTimer` 自己的选择逻辑，未改）、oneshot 仍移除、周期仍续约、
    //   回调帧仍逐字节同样铺。唯一差别 = **到期判定的粒度是 4096 条 guest 指令**（与 `--time-limit`
    //   同一个口径）；本轮 300 帧里 `synthetic: 定时器回调=0` ⇒ 对读数逐位无影响（A/B 实测见报告）。
    std::uint64_t next_timer_check = 0;
    std::uint64_t timer_due_hint = kNoTimerDue;  // 上次采样时 `timers` 里最早的 due_100ns
    std::uint64_t timer_now_hint = 0;            // 上次采样的 `clock_.now100ns()`（同一份时钟）
    // ★ 桩页判据的**一次减法**：取注册表自己的 page/slots（与 `byStubEa` 同一个来源，⛔ 不取 layout_）。
    const std::uint32_t stub_page = shims_.stubPage();
    const std::uint32_t stub_span = shims_.stubSlots() * 4u;
    // 定时器泵的"最早到期时间"（只供上面的节流用；O(timers) 且**只在采样点/触发后**调用）。
    auto earliestTimerDue = [&]() -> std::uint64_t {
        std::uint64_t due = kNoTimerDue;
        for (const GuestTimer& t : cpu_.shim.timers) {
            if (t.due_100ns < due) due = t.due_100ns;
        }
        return due;
    };
    std::uint32_t ea = cpu_.eip;
#if defined(LIFT_AOT_HOST_DEPTH_GUARD) && LIFT_AOT_HOST_DEPTH_GUARD
    // ★ I6（宿主 call 深度守卫，`.tmp/aot-gpr-ssa/s7-poison/design.md` §3.1）：装在这里 = `audio_.begin()`
    //   **之后**（feeder 的 `audio_cpu_` 副本已经拿到 `limit_addr == 0`，另一条宿主栈不参与判定）。
    //   口径：`depth = base - frame`，**字节**；探针在 `runtime/lift_abi.cpp` 的 `lift_tick`
    //   （每块边界一次，且是在最深那一帧里被调的）。
    //   · 上限：`LIFT_AOT_HOST_DEPTH_LIMIT=<字节>` 覆盖；`0` = 关（A/B / 排障用）。
    //   · 为什么缺省值是一个**远小于**真实栈容量的数：mac 主线程栈 8 MiB / win32 `emulator-lift-aot`
    //     链接时 `/STACK:33554432`（32 MiB）。缺省 1 MiB = 留 7 MiB / 31 MiB 余量，同时比实测最大
    //     深度（见 `contagion-report.md` 的读数）大一个数量级 ⇒ **保守但足够大**。
    //   · 越限 ⇒ 一行诊断 + `_Exit(70)`（`runtime/host_depth.h` 的 `kHostCallDepthExitCode`）。
    {
        std::uint64_t limit_bytes = kDefaultHostCallDepthBytes;
        if (const char* env = std::getenv("LIFT_AOT_HOST_DEPTH_LIMIT")) {
            char* end = nullptr;
            const unsigned long long v = std::strtoull(env, &end, 10);
            if (end != nullptr && *end == '\0') limit_bytes = static_cast<std::uint64_t>(v);
        }
        if (limit_bytes != 0) {
            const std::uintptr_t base = LIFT_HOST_FRAME_ADDRESS();
            const std::uint64_t lim = std::min<std::uint64_t>(limit_bytes, 0xFFFFFFFFu);
            cpu_.host_call_depth = lift::HostCallDepth{};
            cpu_.host_call_depth.base = base;
            cpu_.host_call_depth.limit = static_cast<std::uint32_t>(lim);
            cpu_.host_call_depth.limit_addr =
                base > lim ? base - static_cast<std::uintptr_t>(lim) : 1u;
            // ★ 热路径只比较 `low`：跟踪开 ⇒ 从 `base` 起（每次刷新最深记录进慢路径）；
            //   跟踪关 ⇒ 直接等于触发水位（只在越限时进慢路径）。两者都是"打破记录才动"。
            cpu_.host_call_depth.track = true;
            cpu_.host_call_depth.low = base;
        }
    }
#endif  // LIFT_AOT_HOST_DEPTH_GUARD
    // ★ guest fault 现场（`runtime/fault_state.h`）：**入口登记一次**（⛔ 不是每块 / 每帧）。
    //   `block_ea` 指向本函数的 `ea` ⇒ fault 时读到的就是当前派发块的 EA（lifted 代码不逐条更新
    //   `cpu_.eip`）。★ A′：`%st` 与 `cpu_` 是同一份内存 ⇒ `cpu_` 就是活现场，`regs = nullptr`
    //   + `regs_aliased_cpu = true`（打印时不再尝试整块搬运）。收口处清除。
    GuestFaultSite fault_site;
    fault_site.cpu = &cpu_;
    fault_site.regs = nullptr;
    fault_site.regs_aliased_cpu = true;
    fault_site.block_ea = &ea;
    fault_site.stub_page = stub_page;
    fault_site.stub_span = stub_span;
    setGuestFaultSite(fault_site);

    // ★ `--profile` ②：**派发归因**（自计时间隔法 / self-time）。
    //   每 `kDispatchStride` 次派发取一次 TSC，把"距上次采样之间消耗的 ticks"整笔记到
    //   **这次采样的入口 EA** 上。⛔ 不逐次计时（两次取时就与一个块同量级，仪器会喧宾夺主）；
    //   开档的逐次成本只有一条 `++` 与一次比较。
    //   ★ 第一个样本只立基线：它没有"上一个采样点"，强行记会把启动前的未知区间算进去。
    auto profileDispatchSample = [&](std::uint32_t at_ea) {
        if constexpr (!lift::kInstrument) return;  // OFF 档整条消失（调用点也已被 `if constexpr` 门住）
        if (!prof_.on) return;
        ++prof_.dispatch_calls;
        if (++prof_.dispatch_seen < AotProfile::kDispatchStride) return;
        prof_.dispatch_seen = 0;
        const std::uint64_t now = profileTicks();
        if (prof_.dispatch_last == 0) {
            prof_.dispatch_last = now;
            return;
        }
        const std::uint64_t delta = now - prof_.dispatch_last;
        prof_.dispatch_last = now;
        prof_.dispatch_total += delta;
        ++prof_.dispatch_samples;
        auto& slot = prof_.dispatch_by_ea[at_ea];
        ++slot.first;
        slot.second += delta;
    };

    // ★ lift-opt #5（2026-11-22）：派发序言的**循环不变量外提** + 门重排。
    //   · `opts` 是 `const AotRunOptions&`（`run()` 的签名）⇒ 循环体**不可能**改它；
    //     `time_limit_sec / until_ea / max_insns / stop_requested` 对整轮 run 是常量
    //     ⇒ 每派发省 4-6 次 load（旧形状每次都读）。
    //   · `audio_.enabled()` == `mode_ != AudioMode::Off`，而 `mode_` **只**在 `begin()`（在循环之前）
    //     与 `end()`（在循环之后）里被写（`audio.cpp` 的 Sdl⇒Off 回退也在 `begin()` 内）
    //     ⇒ 对整轮 run 是常量。
    //   · 两个**一次性 latch**（④ recovery / ④' skip-logo）合成一个 bool：两者都是"命中一次就
    //     再也不看"的判据，中间没有能改它们的语句 ⇒ 一次 load 代替三次。
    const bool has_time_limit = opts.time_limit_sec > 0.0;
    const bool has_until = opts.until_ea != 0;
    const std::uint32_t until_ea = opts.until_ea;
    const std::uint64_t max_insns = opts.max_insns;
    const bool* const stop_requested = opts.stop_requested;
    // ★ 停因来源 / code：热路径仍只读 `stop_requested`（一次 bool load）；这两格只在它成立后才读。
    const std::uint8_t* const stop_source = opts.stop_source;
    const int* const stop_code = opts.stop_code;
    const bool audio_enabled = audio_.enabled();
    // ★ 临时诊断（`LIFT_CALL_DIAG=1`）的**口径前提**：窗口状态是 thread_local ⇒ 音频 feeder 线程
    //   （它自己的 IR 执行器也会调 `lookupUncounted`）里的调用**不计入**。audio off 时没有 feeder
    //   ⇒ 全部计数都在主线程。audio 非 off + opt-in ⇒ **一行** stderr，⛔ 不让读数静默失真。
    if (call_diag_on && audio_enabled) {
        std::fprintf(stderr,
                     "[aot] ⚠ LIFT_CALL_DIAG=1 且音频未关（--audio off 才是计数口径）："
                     "音频 feeder 线程的 guest 调用不计入 ⇒ 本 run 的 call-diag 读数不可信\n");
    }
    bool one_shot_pending = !recovery_bypass_checked_ || (skip_logo_ && !skip_logo_checked_);

    for (;;) {
        // ★ 窗口 profile 的**第一个**取时点（`win_.on` 为假时这一步只付一次 bool 读）：
        //   `t_a` = 块顶（= boundary 桶的起点），`t_b` 在分派前取（见 ⑥ 之前）。
        //   只有被选中的迭代取时（小窗口全量 / 大窗口 1/64）⇒ 成本 ~1 ns/派发。
        std::uint64_t win_a = 0;
        std::uint64_t win_b = 0;
        bool win_sample = false;
        if constexpr (lift::kInstrument) {
            if (win_.on) {
                ++win_.iter;
                win_sample = win_.sampleDue();
                if (win_sample) {
                    win_a = windowNowNs();
                    ++win_.sampled;
                }
            }
        }
        // ★ 块边界：lifted 代码已经把寄存器写进 `cpu_`（`%st` 别名）⇒ 这里只定 `cpu_.eip`。
        //   ⛔ A′ 之前这里是一次 `liftRegsToCpu`（22 条/派发）；现在结构上不存在。
        cpu_.eip = ea;
        // ★ direct-clock（§5.2，opt-in）：direct 命中到**本次** trampoline 边界的 guest 条数。
        //   · 默认档 `clock_gap_on == false` ⇒ 连这次 load 都不做；
        //   · 同一区间内多次 direct 只有**第一次**被记（helper 的 `last == 0` 才写）⇒ 量的是完整
        //     的"无 trampoline 区间"，⛔ 不是最后一次命中到边界的低估；
        //   · `last` 只在 helper 里写、这里读并清 0 ⇒ 每个区间只量一次。
        if constexpr (lift::kInstrument) {
            if (clock_gap_on) {
                const std::uint64_t last =
                    lift::liftClockDirectLastInsns.load(std::memory_order_relaxed);
                if (last != 0) {
                    lift::liftClockDirectLastInsns.store(0, std::memory_order_relaxed);
                    const std::uint64_t gap = cpu_.insns >= last ? cpu_.insns - last : 0;
                    std::uint64_t prev =
                        lift::liftClockDirectMaxGapInsns.load(std::memory_order_relaxed);
                    while (gap > prev &&
                           !lift::liftClockDirectMaxGapInsns.compare_exchange_weak(
                               prev, gap, std::memory_order_relaxed, std::memory_order_relaxed)) {
                    }
                    lift::liftClockDirectMaxGapCount.fetch_add(1, std::memory_order_relaxed);
                }
            }
        }

        // ---- ⓪− 控制层闸门（`--control-root`；缺省 nullptr ⇒ 只有一次判空）----
        //   ★ 位置 = 寄存器同步之后、合成 EA 泵之前（`design-review.md` §1 第 2 条的裁决）：
        //     此刻 `cpu_` 已与 lifted 侧一致、`ea` = 本轮块入口、没有 in-flight shim。
        //   ★ **只写一个数据槽的语义**：`serve()` 动宿主对象（时钟冻结 / `postQuit` / 置停标志），
        //     唯一会改 guest 内存的是 `global-set`（主线程在这里写**一个** global 数据槽；⛔ 不写
        //     `cpu_`）⇒ 返回后**不需要**反向同步；下一块从内存重新加载，写完立刻可见。
        //     暂停对 guest 不可见（寄存器现场没被改）。
        //   ★ 返回 true = 已置停（客户端 `quit` / idle / orphan）⇒ 立即收口，⛔ 不再进下一块。
        //   ★ lift-opt #5：两次 `control_ != nullptr` 判空合并成一层（两次判空之间没有任何
        //     能改 `control_` 的语句）⇒ 每派发省一次 load + 一次分支。判据与顺序逐字不变：
        //     先「重停谓词」，再「置停标志」。
        if (control_ != nullptr) {
            if (control_->pending() || (control_->watching() && cpu_.insns >= next_control_check)) {
                Control::Context gate_ctx;
                gate_ctx.clock = &clock_;
                gate_ctx.windows = &windows_;
                gate_ctx.stop_requested = &control_stop_;
                gate_ctx.paused_at = "block";
                gate_ctx.host = this;
                if (control_->serve(gate_ctx)) {
                    r.reason = AotStop::Stopped;
                    r.detail = "control: quit";
                    cpu_.running = false;
                    break;
                }
                next_control_check = cpu_.insns + kCheckStride;
            }
            // ★ 置停可能发生在**上一个块边界之后**（Present 闸门里的 `quit` / idle / orphan）：
            //   块边界读一次 bool（`control_ == nullptr` 时连这一读都不付）⇒ 立即收口，⛔ 不再进下一块。
            if (control_stop_) {
                r.reason = AotStop::Stopped;
                r.detail = "control: quit";
                cpu_.running = false;
                break;
            }
        }

        // ---- ⓪ 外部停止请求（`--input-plan` 的 `quit`；`AotRunOptions::stop_requested`）----
        //   ★ 与解释器臂**同一条口径**（`machine.cpp:1270`：`actuator().quitRequested()` ⇒
        //     `Stopped` + detail `… quit`）：本次运行在**下一个块边界**收口，⛔ 不等 guest 自己退出。
        //     不等它的理由：guest 的停机路径可能不在闭包里（实测 WM_QUIT 之后停在 `00513B90`
        //     ⇒ `decode-error`，退出码 2），那与"quit 是正常结局"这条语义冲突。
        //   ★ 判据只读一个 bool（读点在主线程写、这里主线程读）⇒ 缺省 nullptr 时是一条判空。
        if (stop_requested != nullptr && *stop_requested) {
            // ★ 归因（C2a；2026-12-01 加 `exit`）：`stop_source` 说**谁**请求的停机 ——
            //   2 = 插件 `ctx.exit(code)`（`PluginExit`，verdict 按 code），否则旧口径 `Stopped`。
            //   ★ 优先级（design §4.5）：控制层 `serve()` 在更上面先判；块内 guest `ExitProcess` /
            //     `--max-frames` 在 shim 返回后**立即** break（不回块顶）⇒ 它们先。
            const std::uint8_t source = stop_source != nullptr ? *stop_source : kStopSourceNone;
            if (source == kStopSourcePluginExit) {
                r.reason = AotStop::PluginExit;
                r.plugin_exit_code = stop_code != nullptr ? *stop_code : 0;
                r.detail = "plugin: exit (code " + std::to_string(r.plugin_exit_code) + ")";
            } else {
                r.reason = AotStop::Stopped;
                // ★ 唯一生产者 = `--input-plan` 的 `quit` 或 `--plugin` 的 `ctx.quit()`
                //   （两者互斥）。缺省 `stop_detail == nullptr` ⇒ **逐字**保持旧文本。
                r.detail = opts.stop_detail != nullptr ? opts.stop_detail : "input-plan: quit";
            }
            cpu_.running = false;
            break;
        }

        // ---- ① `--time-limit`（每 4096 条查一次墙钟；machine.cpp:1148-1157）----
        //   ★ lift-opt #5：`time_limit_sec > 0.0` 外提到循环外 ⇒ 每派发只剩一次整数比较。
        if (has_time_limit && cpu_.insns >= next_time_check) {
            const auto now = std::chrono::steady_clock::now();
            // ★ 暂停不是运行时间（父级 2026-11-16 裁决 / 判据 6）：`--time-limit` 与 guest 时钟同口径
            //   扣掉累计暂停。没有暂停过 ⇒ `pausedTotalMs() == 0` ⇒ 与改动前逐位等价。
            double elapsed = std::chrono::duration<double>(now - wall_start).count();
            elapsed -= static_cast<double>(clock_.pausedTotalMs()) / 1000.0;
            if (elapsed >= opts.time_limit_sec) {
                r.reason = AotStop::TimeLimit;
                r.detail = "达到 --time-limit（墙钟上限，已扣暂停）";
                break;
            }
            next_time_check = cpu_.insns + kCheckStride;
        }

        // ---- ② 三个合成 EA（必须在"桩 EA ⇒ lift_shim"之前）----
        //   ★ 顺序的真正理由：它们**不在派发表里**（是宿主合成的返回点，不是镜像里的代码），
        //     晚于 ③ 的查表就会落 `DecodeError`（`aot_run.cpp:800-814` 的响亮停）。
        //   ⛔ 旧注释写的「它们都落在桩页范围内」是**假的**：`0x7FFEF004/008/010/014` 全在桩页
        //     上界 `0x7FFE9000` **之上**（桩页 = `[0x7FFE1000, 0x7FFE9000)`，`image.h` 的 `GuestLayout::shim_page`）；
        //     页内判定（`stub_off < stub_span`）对它们恒假 ⇒ 它们从来不是"桩 EA"。
        //   ★ P（P2 §3.1）：泵的三条**首判**在循环里内联（≈13 条），只有命中才进 `pumpSyntheticEas`
        //     （原函数一行不改）—— 旧形状每派发付一次 `bl` + 泵的 fast path ≈29 条。
        //     ⛔ 不把 `seh_.busy()` 提到循环顶缓存：泵自己可能改 SEH 状态（`pumpSeh` 的
        //     `setDispatchPending(false)`）⇒ ⑤ 的定时器闸门会读到旧值（用 8 条换一次语义偏差不值）。
        //   ★ 判据与泵内首判逐字等价：cont / timer 两个 EA 命中 ⇒ 泵走那两条分支；`seh_.busy()` 命中
        //     ⇒ 泵走 `pumpSeh`；都不命中 ⇒ 泵只会返回 `NotHandled`（= 这里的 else）。
        const Pump pumped =
            (cpu_.eip == GuestCallStack::kContinuationEa || cpu_.eip == kTimerCallbackReturnEa ||
             seh_.busy())
                ? pumpSyntheticEas(r)
                : Pump::NotHandled;
        if (pumped == Pump::Stop) break;
        if (pumped == Pump::Handled) {
            // 泵可能改了 esp / eip / 寄存器（铺帧 / 恢复现场 / SEH 转移）—— 它改的就是 `cpu_`
            // 本身（A′：`%st` 已是别名）⇒ 反向同步不需要了，只要把块 EA 接上。
            ea = cpu_.eip;
            continue;
        }

        // ---- ③ `--until` / `--max-insns`（块边界；machine.cpp:1356-1363）----
        //   ★ lift-opt #5：`until_ea` / `max_insns` 外提到循环外（`opts` 是 const 引用）。
        if (has_until && ea == until_ea) {
            r.reason = AotStop::UntilEa;
            break;
        }
        if (max_insns != 0 && cpu_.insns >= max_insns) {
            r.reason = AotStop::MaxInsns;
            break;
        }

        // ★ lift-opt #5：两个**一次性 latch** 合成一个 bool 门（`one_shot_pending`）。
        //   为什么等价：两者都是"命中一次就再也不看"的判据，二者之间**没有**任何能改
        //   `recovery_bypass_checked_` / `skip_logo_checked_` 的语句，也不存在"先读完 ④ 才能
        //   判 ④'"的依赖（④ 写的是 `cpu_.eax()`，④' 读的正是它 —— 顺序**原样保留**）。
        //   门关掉之后（两个 latch 都不再可能命中）每派发只剩一次 load + 一次分支。
        if (one_shot_pending) {
        // ---- ④ `--accept-recovery-dialog` 的默认"绕过"（EAX := 0；machine.cpp:1369-1376）----
        //   ★ 这是默认档就改写 guest 寄存器的钩子（T2 §1.2 #14）：不实现它 boot 会弹系统框并挂住。
        //   只应用一次；`cpu_` 就是寄存器真源（A′：`%st` 别名）⇒ 只写这一处。
        if (!recovery_bypass_checked_ && ea == kRecoveryCheckEa) {
            recovery_bypass_checked_ = true;
            recovery_bypass_prior_eax_ = cpu_.eax();
            cpu_.eax() = 0;
            recovery_bypass_applied_ = true;
        }

        // ---- ④' `--skip-logo`：一次性 latch，与解释器**同一格内存**（真源 `machine.cpp:1377-1401`）----
        //   ★ 钩子点是 `0x004BAA33`，不是解释器的 `0x004BAA37`（理由见 `aot_host.h` 的常量注释：
        //     0x4BAA37 只是同函数内部块，派发表里没有它 ⇒ 挂那里**永不命中**）。
        //   ★ 此刻 `cpu_` 已经是 lifted 侧的最新现场（A′：`%st` 别名）⇒ `cpu_.eax()` 就是
        //     `sub_415640`（`T_Command` 构造）的返回值；`0x4BAA33` → `0x4BAA37` 之间只有一条
        //     `jmp short`（无语义）⇒ 在这里写 `+0x5EB5C` 与解释器在 `0x4BAA37` 写**逐位等价**，
        //     而且同样发生在 `0x4BAA3A` 的 `mov ds:dword_55E1BC, eax`（指针发布）之前。
        //   ★ 只写 **guest 内存**：不改 eip / 不改任何寄存器 ⇒ 不需要任何寄存器同步。
        //   ★ "初值不是 1" / "对象不可写"两条异常分支照解释器保留（⛔ 不静默）。
        if (skip_logo_ && !skip_logo_checked_ && ea == kSkipLogoHookEa) {
            skip_logo_checked_ = true;
            const std::uint32_t object = cpu_.eax();
            skip_logo_object_ = object;
            if (object != 0 && mem_.committed(object + kSkipLogoFieldOffset, 4)) {
                skip_logo_prior_value_ = mem_.rd32(object + kSkipLogoFieldOffset);
                mem_.wr32(object + kSkipLogoFieldOffset, 0);
                skip_logo_applied_ = true;
                // ★ latch 命中读数（A 的判据就是这一行）：命中 EA / 写入的 guest EA / 写入的值。
                //   ★ 开发者读数 ⇒ 只给 `--log-level info`（默认档只留出错 / 警告；收口的
                //     `skip-logo : applied …` 在同一道门里）。
                if (lift::logConfig().level >= lift::LogLevel::Info) {
                    std::printf("[skip-logo] hit @ %08X：T_Command=0x%08X ⇒ 写 [0x%08X] = 0（写前 %u）\n",
                                kSkipLogoHookEa, object, object + kSkipLogoFieldOffset,
                                skip_logo_prior_value_);
                }
                if (skip_logo_prior_value_ != 1) {
                    std::fprintf(stderr,
                                 "[skip-logo] ⚠ 初值不是 1（读到 %u）：写 0 仍执行，但钩子/字段可能已漂\n",
                                 skip_logo_prior_value_);
                }
            } else {
                std::fprintf(stderr,
                             "[skip-logo] 钩子 @ %08X 命中，但对象指针 0x%08X 不可写（+0x%05X）⇒ 未应用\n",
                             kSkipLogoHookEa, object, kSkipLogoFieldOffset);
            }
        }
        // 门刷新：两个 latch 都"再也不可能命中" ⇒ 关掉（严格按上面两个判据重算，不是猜的）。
        one_shot_pending = !recovery_bypass_checked_ || (skip_logo_ && !skip_logo_checked_);
        }

        // ---- ⑤ 到期的 winmm 定时器在**块边界**触发（machine.cpp:1402-1418）----
        //   ⛔ 不嵌套：一个回调没跑完就不再触发下一个；嵌套 guest 调用 / SEH 期间也不触发。
        //   ★ S2 节流：`timers.empty()` 之外的判定用**缓存的比较量**，只在每 kCheckStride 条
        //     guest 指令时取一次 `clock_.now100ns()`（⛔ 不每轮派发取时；旧实现每轮一次 ≈ 21 ns）。
        //     `timer_due_hint <= timer_now_hint` ⇔ "上次采样时刻已经有定时器到期"
        //     ⇔ `fireDueTimer` 会选中一个（它的选择逻辑与判据**一个字都没改**）。
        //   ★ lift-opt #5：`timers.empty()` 提到最前 —— 它是唯一能区分"这一跑根本不用管定时器"
        //     的条件（FELLOW 切换帧里它恒空）⇒ 空表时每派发从 5 次成员读降到 1 次。
        //     其余四项都是**纯读**；`seh_.busy()` 仍然每轮现读（⛔ 不缓存，理由见 ②）。
        if (!cpu_.shim.timers.empty() && !calls_.active() && !cpu_.shim.timer_firing &&
            !cpu_.shim.callback.active && !seh_.busy()) {
            if (cpu_.insns >= next_timer_check) {
                next_timer_check = cpu_.insns + kCheckStride;
                timer_now_hint = clock_.now100ns();
                timer_due_hint = earliestTimerDue();
            }
            if (timer_due_hint <= timer_now_hint) {  // ★ 绝大多数轮次：这一次整数比较就是全部开销
                if (fireDueTimer(r)) {
                    // 回调要跑很久（它自己也可能 timeSetEvent / timeKillEvent）⇒ 用**新的**采样
                    // 重算，⛔ 不拿旧 now 再判一次（否则周期定时器会按"旧时刻"空转重复触发）。
                    timer_now_hint = clock_.now100ns();
                    timer_due_hint = earliestTimerDue();
                    ea = cpu_.eip;
                    continue;
                }
                // `fireDueTimer` 报"没有到期的"（拿到更新的一次 now 之后）⇒ 把缓存刷新成事实。
                timer_due_hint = earliestTimerDue();
                if (r.reason != AotStop::None) break;
            }
        }

        // ---- ⑤' 音频 feeder 的**失败面**（块边界；只在音频开启时付一次原子读）----
        //   ★ 混音 / 喂料都在宿主线程（mixer + feeder），主线程**不再泵**：块边界只剩这条只读判据。
        //     feeder 挂了必须**停**并点名，⛔ 不许变成"继续跑但没声"。
        //   ★ `--audio off` 是**缺省档** ⇒ 它的代价必须是循环外那一个 bool + 一次分支（零级）。
        if (audio_enabled && audio_.feederFailed()) {
            r.reason = AotStop::Unimplemented;
            r.detail = "音频 feeder 线程失败：" + audio_.feederErrorText();
            break;
        }

        // ---- ⑤'' winmm 回调失败面（块边界；一次 relaxed atomic 读）----
        //   ★ 不能每块写 `winmm_.failed(&why)`：它 lock mu_（与回调线程抢同一把锁，C0-2）。
        //     `failedFast()` 是唯一的无锁判据；只有命中后才进冷路径（锁 + 字符串）。
        //   ★ 停因归 `Unimplemented`（⛔ 不归 `Stopped`）：定时器回调跑不下去是我方执行能力缺口。
        if (winmm_.failedFast()) {
            std::string why;
            (void)winmm_.failed(&why);
            r.reason = AotStop::Unimplemented;
            r.detail = "winmm 定时器线程失败：" + why;
            break;
        }

        // ---- ⑥ 分派：shim 桩 EA → `lift_shim`；否则派发表 → `lift_cc_<根>`；都不是 ⇒ 响亮停 ----
        //   ★ 桩 EA 的判据与解释器同一份来源：`ShimRegistry` 的桩页（AOT 没有块缓存）。
        //   ★ 形状是**一次无符号减法 + 一次比较**（S1）：
        //       off = ea - stub_page   // 无符号：ea < page ⇒ 巨大值 ⇒ 一定落在页外
        //       off < stub_span        // 1 次 compare
        //     ⛔ 不再单独算 `in_stub_page`（旧代码先花一次 `byStubEa` 的**线性扫描**，
        //     `&&` 顺序让它白付；现在页内才查表，页外连表都不碰）。
        //   ★ 为什么可以**不**测 `(ea & 3) == 0`：登记期断言（`ShimRegistry::checkStubEaShape`，
        //     响亮停）把桩 EA 的形状钉成 `page + slot*4` ⇒ "页内未对齐 ⇒ 一定不是桩 EA"是**前提**。
        //     万一真有一个页内未对齐 EA（只有 guest 跳进桩页中间才可能），槽位索引的二次校验会
        //     拒掉它 ⇒ `def == nullptr` ⇒ `lift_shim` 的 trap 路径（响亮停）。
        //   ★ 槽位索引表在**页内**才被访问：一次数组取 + 一次 `stub_ea` 校验（`byStubEa`，无锁）。
        // ★ 窗口 profile：`t_b` = 分派前（boundary 桶的终点；`lift`/`shim` 桶的起点）。
        if constexpr (lift::kInstrument) {
            if (win_sample) win_b = windowNowNs();
        }
        const std::uint32_t stub_off = ea - stub_page;
        const bool in_stub_page = stub_off < stub_span;
        const ShimDef* def = in_stub_page ? shims_.byStubEa(ea) : nullptr;
        if (in_stub_page) {
            if constexpr (lift::kInstrument) {
                ++r.dispatches;
                ++r.shim_calls;
                profileDispatchSample(ea);
            }
            // ★ trace 的 env 判定也受编译期开关管：OFF 档 `trace_on` 恒 false（不读 env、不打行）。
            const bool trace_on = lift::kInstrument && shimTraceOn();
            if constexpr (lift::kInstrument) {
                if (trace_on) {
                    std::fprintf(stderr, "[aot-shim] %llu ins=%-9llu %s!%s stub=%08X ret=%08X\n",
                                 static_cast<unsigned long long>(r.shim_calls),
                                 static_cast<unsigned long long>(cpu_.insns),
                                 def != nullptr ? def->module.c_str() : "(?)",
                                 def != nullptr ? def->name.c_str() : "(unknown-stub)", ea,
                                 mem_.rd32(cpu_.esp()));
                }
            }
            // ★ `--profile` ④：**shim 归因**（每 `kShimStride` 次**该 shim 自己的**调用采样一次）。
            //   口径与解释器 `--profile` 的 `shimmax` **相反**：这里要**总量**（采样 ns 之和 +
            //   按总调用数折算），不是"最慢一次"。总调用数不在这里记 —— 直接读 `ShimDef::call_count`。
            //   ★ 为什么是"每个 shim 各自"而不是全体调用数：`invoke` 在**入口**才 `++call_count`
            //     ⇒ 这里的 `call_count + 1` 就是本次序号。若按全体 1/1024，调用数只有几百的
            //     `D3D9::Present`（300 次）会拿到 0–1 个样本 ⇒ 它那一行的"总量"整块失真。
            const bool shim_sample =
                lift::kInstrument && prof_.on && def != nullptr &&
                ((lift::shimCallCount(*def) + 1u) % AotProfile::kShimStride) == 0;
            std::uint64_t shim_t0 = 0;
            if constexpr (lift::kInstrument) {
                if (shim_sample) {
                    shim_t0 = profileTicks();
                }
            }
            // ★ S3：**把已解析的 id 递下去**（`def->id + 1`；0 = 不知道 ⇒ 回退 `lift_shim` 的反查）。
            //   `lift_shim` 自己每次都要 `cache->peek`（AOT `cpu.cache == nullptr` ⇒ 恒 miss）+
            //   `idForStub`（旧实现 = 拿锁 + 线性扫 385 项）。这里已经拿到 def ⇒ 不该再付那笔。
            const std::uint32_t shim_id1 = def != nullptr ? def->id + 1u : 0u;
            // ★ 窗口 profile 的 `shim` 桶 + `--profile-slow-frames` 的**按帧**分桶：**共用同一对取时**
            //   （⛔ 不要各取一次 —— 两把取时是两笔仪器税，而且会给出两个不同的 shim 墙钟）。
            //   口径与原来逐字相同：`shim` 桶**精确**（每次调用 2 次取时；shim 只占派发 ~1.4%）。
            //   ★ `def_id` 在**下调之前**取：`lift_shim` 里可能 `addRuntime`（`defs_` 扩容）⇒ 调用后
            //     那个指针可能已失效（`shims.h` 的警告），⛔ 不要读 `def->id`。
            const std::uint32_t def_id = def != nullptr ? def->id : 0u;
            const bool shim_timed =
                lift::kInstrument && (win_.on || frame_prof_.on) && def != nullptr;
            std::uint64_t shim_wall_t0 = 0;
            if constexpr (lift::kInstrument) {
                if (shim_timed) shim_wall_t0 = windowNowNs();
            }
            // ★ M2′（2026-11-29）：`timeGetTime` 的**trampoline 内**快路径。
            //   B2′ 只认 `call [IAT 槽]`；REIGN 卡顿帧的热站点是 `mov ebx, timeGetTime` + `call ebx`
            //   （寄存器间接）⇒ 95.4 万次调用仍走 `lift_dyn` → 这里。M2′ 只换"**怎么执行 shim**"：
            //   判据 = `runtime/shim_clock_fast.h` 的 `clockMsShimFastAllowed`（五个前提），执行 =
            //   `liftClockMsShimFast`（读宿主 Clock + 写 EAX / `+4` ESP / 置 EIP + `called/call_count`）。
            //   ⛔ **不换**"执行完做什么"：下面的 `logPresentedFrames` / `!cpu_.running` 归类 /
            //      `kLiftHalt` / `ea = next` / `--max-frames` / `continue` 一行不动（design §1.5 的
            //      后置段就是那张表：帧读数、DDraw Flip 闸门、停机归类、定时器泵）。
            //   ★ 为什么**不需要** `timers.empty()` 闸门（B2′ 那条需要）：定时器泵在**同一循环的顶部**
            //     （本文件 ⑤，块边界），本分支不跳过任何块边界 ⇒ 定时器照常触发；而且
            //     `timeGetTime` 自己不泵定时器（见 `shimTimeGetTime`），所以"本应在 shim 里跑的
            //     定时器回调"不存在。
            //   ★ 计时采样照旧包住这一段 ⇒ 快路径的 `shim_ms` 应≈0、`calls` 次数不变。
            const bool clock_fast =
                lift::clockMsShimFastAllowed(cpu_, def, trace_on, opts.no_shim_clock_fast);
            // ★ M4（2026-11-30）：`PeekMessageA` 的**直呼**快路径（判据 + 执行叶子见
            //   `runtime/shim_peek_fast.h`）。与 M2′ 同一条纪律：只换"**怎么执行 shim**"，
            //   后置段（`logPresentedFrames` / `!cpu_.running` 归类 / `kLiftHalt` / `ea = next` /
            //   `--max-frames` / `continue`）一行不动，计时采样仍包住。
            //   ⛔ 不要在这里写"空队列早退"：消息队列语义只有 `shimPeekMessageA` 一份实现。
            const bool peek_fast =
                !clock_fast && lift::peekShimFastAllowed(cpu_, def, trace_on, opts.no_shim_peek_fast);
            const std::uint32_t next = clock_fast ? lift::liftClockMsShimFast(cpu_, *def)
                                        : peek_fast ? lift::liftPeekShimFast(cpu_, *def)
                                                    : ::lift_shim_id(shim_id1, ea, liftRegsView(cpu_), &cpu_);
            if constexpr (lift::kInstrument) {
                if (shim_timed) {
                    const std::uint64_t shim_dt = windowNowNs() - shim_wall_t0;
                    if (win_.on) win_.noteShim(def_id, shim_dt);
                    // ★ 只累计**主线程**：这条分支在主执行循环里 ⇒ 音频 feeder 线程的 shim 调用
                    //   （走 `aot_feeder.cpp` 自己的 IR 执行器）**结构上进不来**。
                    if (frame_prof_.on) frame_prof_.noteShim(def_id, shim_dt);
                }
                if (win_sample) win_.noteBoundary(win_a, win_b);
                if (shim_sample) {
                    const std::uint64_t delta = profileTicks() - shim_t0;
                    const std::string key = def != nullptr ? (def->module + "!" + def->name)
                                                           : std::string("(unknown-stub)");
                    auto& st = prof_.shim_by_name[key];
                    ++st.n;
                    st.ticks += delta;
                }
            }
            // ★ 每帧 `lastHash` 读数（D）：Present 只在 shim 路径上发生；必须在 `!cpu_.running`
            //   **之前**打 —— `--max-frames` 现在是两条 Present shim 自己在 `present()` 之后置停的，
            //   晚一步就会丢掉最后一帧的读数。★ 位置/顺序**不动**，只加 `frame_watch` 门（设计 §2.2）。
            //   OFF 档整段编译期消失（连那一次 bool load 都没有）。
            if constexpr (lift::kInstrument) {
                if (frame_readout_wanted_) logPresentedFrames();
            }
            // `lift_shim` 自己把整块状态回读进了 `*st`；`cpu_` 与它一致（同一次调用里同步过）。
            if (!cpu_.running) {
                classifyShimStop(shim_id1, r);
                break;
            }
            if (next == ::kLiftHalt) {
                // `lift_shim` 只有 `running == false` 才返回哨兵 ⇒ 走到这里是内部不一致，仍然响亮停。
                r.reason = AotStop::Unimplemented;
                r.detail = "lift_shim 返回了 kLiftHalt 但 cpu.running 仍为 true（宿主内部不一致）";
                break;
            }
            ea = next;
            // ★ `--max-frames` 的权威**不在这里**：两条呈现路径（D3D9 Present / DDraw Flip）
            //   都在 `present()` 之后自己置停 ⇒ 上面那条 `!cpu_.running` 先命中，`classifyShimStop`
            //   给出 `Stopped` + `max-frames（shim …）`。⛔ 不要再加一条每 shim 的帧数兜底
            //   （那会多付一次帧数读，并让两条路径的 detail 文本再次分叉）。
            continue;
        }

        // ★ P2 §3.2：`comparisons` 只在 `--profile` 开档时记（`stats.comparisons` / `max_probes` 同）；
        //   缺省档传 nullptr ⇒ 查找里连那两个统计写都不做。⚠ 缺省档的 `probe :` / `table :` 两行
        //   因此打 `n/a`（`DispatchStats::comparisons_armed`），⛔ 不是 `0`；下面的 `decode-error`
        //   同样只在开档时才报 N（`lookups/hits/misses` 不受影响 —— 它们才是语义指纹里的 `table misses`）。
        std::uint64_t comparisons = 0;
        const LiftFn fn = lookup(ea, dispatch_stats, prof_.on ? &comparisons : nullptr);
        if (fn == nullptr) {
            // ★ **响亮停**并点名 EA（D10 P4）：⛔ 不设"返回哨兵 = 结束"的约定，也⛔ 不静默当普通 EA。
            r.reason = AotStop::DecodeError;
            if (ea == 0xFFFFFFFFu) {
                r.detail = "EA 0xFFFFFFFF = 栈底返回地址哨兵：guest 一路 `ret` 到了栈哨兵，派发表里没有它"
                           "（⛔ 不当成\"正常结束\"）";
            } else {
                // ★ 缺省档**没有**记比较数 ⇒ ⛔ 不许打印"查找 0 次比较"（假诊断）。这条是冷错误路径，
                //   开档时 N 照打；没开档就诚实说"未记"，并指出复现方式。
                char buf[320];
                if (prof_.on) {
                    std::snprintf(buf, sizeof(buf),
                                  "EA %08X 既不在派发表里（closure 缺这一行？）也不是 shim 桩 EA ⇒ 响亮停"
                                  "（查找 %llu 次比较；表 %zu 项）",
                                  ea, static_cast<unsigned long long>(comparisons), tableSize());
                } else {
                    std::snprintf(buf, sizeof(buf),
                                  "EA %08X 既不在派发表里（closure 缺这一行？）也不是 shim 桩 EA ⇒ 响亮停"
                                  "（比较数未记（缺省档；开 --profile 复现）；表 %zu 项）",
                                  ea, tableSize());
                }
                r.detail = buf;
            }
            break;
        }
        if constexpr (lift::kInstrument) {
            ++r.dispatches;
            ++r.lifted_calls;
            profileDispatchSample(ea);
            if (win_sample) win_.noteBoundary(win_a, win_b);
        }
        // ★ 临时诊断（`LIFT_MEMCPY_DIAG=1`；缺省 `memcpy_diag_on == false` ⇒ 这整块不执行）。
        //   `_memcpy` 的 cdecl 参数在 guest 栈上：`[esp+4]=dst [esp+8]=src [esp+12]=n`；
        //   `_memset` 的 n 也在 `[esp+12]`。只读，⛔ 不写 guest 状态。
        const bool diag_active = memcpy_diag_on && memcpy_diag::active();
        const bool ea_in_memcpy =
            diag_active && ea >= memcpy_diag::kMemcpyBegin && ea < memcpy_diag::kMemcpyEnd;
        if (diag_active && (ea == memcpy_diag::kMemcpyBegin || ea == memcpy_diag::kMemsetBegin)) {
            const std::uint32_t sp = cpu_.esp();
            const std::uint64_t base = static_cast<std::uint64_t>(sp) + 4u;
            const bool args_ok =
                base + 12u <= 0x100000000ull && mem_.committed(static_cast<std::uint32_t>(base), 12u);
            if (ea == memcpy_diag::kMemcpyBegin) {
                const std::uint32_t dst =
                    args_ok ? mem_.rd32(static_cast<std::uint32_t>(base)) : 0u;
                const std::uint32_t src =
                    args_ok ? mem_.rd32(static_cast<std::uint32_t>(base) + 4u) : 0u;
                const std::uint32_t n =
                    args_ok ? mem_.rd32(static_cast<std::uint32_t>(base) + 8u) : 0u;
                memcpy_diag::noteMemcpyEntry(args_ok, sp, dst, src, n);
            } else if (args_ok) {
                memcpy_diag::noteMemsetCall(mem_.rd32(static_cast<std::uint32_t>(base) + 8u));
            }
        }
        // ★ 区间内派发的 `cpu_.insns` 前后差 = 该派发执行的 guest 条数（`_memcpy` 的 rep/循环都算）。
        const std::uint64_t insns_before = ea_in_memcpy ? cpu_.insns : 0;
        // ★ 临时诊断（`LIFT_CALL_DIAG=1`；缺省 `call_diag_on == false` ⇒ 下面三行全不执行）：
        //   按"派发到该 EA"计数（与 memcpy_diag **同一处判定**，⛔ 不把派发份额换算成调用次数）。
        //   `calls` = 派发到入口 EA 的次数；`dispatches/insns` = 落在候选 `[ea,end)` 的派发量。
        const int cd_idx = (call_diag_on && call_diag::active()) ? call_diag::rangeIndex(ea) : -1;
        std::uint32_t cd_n = 0;
        bool cd_n_ok = false;
        if (cd_idx >= 0 && ea == call_diag::candidate(static_cast<std::size_t>(cd_idx)).ea &&
            call_diag::candidate(static_cast<std::size_t>(cd_idx)).has_n) {
            // cdecl 实参在 guest 栈上：`[esp+12]` 是 n（`_memcpy` / `_memcpy_0` / `_memset` 同一个槽）。
            // 只读；读不出来（未提交 / 越界）就记 n_ok=0，⛔ 不猜。
            const std::uint64_t base = static_cast<std::uint64_t>(cpu_.esp()) + 4u;
            cd_n_ok = base + 12u <= 0x100000000ull &&
                      mem_.committed(static_cast<std::uint32_t>(base), 12u);
            if (cd_n_ok) cd_n = mem_.rd32(static_cast<std::uint32_t>(base) + 8u);
        }
        const std::uint64_t cd_insns_before = cd_idx >= 0 ? cpu_.insns : 0;
        const std::uint32_t next = fn(liftRegsView(cpu_), mem_.host(0), ea, &cpu_);
        if (ea_in_memcpy) memcpy_diag::noteDispatch(ea, cpu_.insns - insns_before);
        if (cd_idx >= 0) call_diag::noteDispatch(cd_idx, ea, cpu_.insns - cd_insns_before, cd_n_ok, cd_n);
        if constexpr (lift::kInstrument) {
            if (win_sample) win_.noteLift(win_b, windowNowNs());
        }
        if (next == ::kLiftHalt) {
            // 生成物里的停机出口：`lift_one` 的 false / `lift_stop`（T1c 的口径）。
            // 解释器把这一类归成 `Unimplemented` + `detail = cpu.stop_why`（T2 §2.2）。
            r.reason = cpu_.running ? AotStop::Unimplemented : hostStopReason(cpu_);
            std::string why = cpu_.stop_why != nullptr ? cpu_.stop_why : "（stop_why 为空）";
            char buf[192];
            std::snprintf(buf, sizeof(buf), "%s（lifted 停机出口 @ %08X）", why.c_str(), ea);
            r.detail = buf;
            break;
        }
        if (!cpu_.running) {
            // 防御：生成物只该通过 `kLiftHalt` 停；真出现"置停但没有哨兵"也要收口（⛔ 不许静默继续）。
            r.reason = hostStopReason(cpu_);
            r.detail = cpu_.stop_why != nullptr ? cpu_.stop_why : "lifted 代码置停但没有返回停机哨兵";
            break;
        }
        ea = next;
    }

    // ---- 收口（只留 guest 语义的读数；真源 machine.cpp:1806-1826）----
    // ★ fault 现场到这里失效（`ea` 是栈上局部变量）⇒ 先摘掉，⛔ 不让收口之后的宿主侧 fault
    //   读到一份悬垂的块 EA / 过期的寄存器。
    clearGuestFaultSite();

    // ---- winmm 收口（P4 · C-1；设计 v2 §1.6）：先放主线程的 guest CS，再在令牌外 join 服务线程 ----
    // ★ 放在 `endWindow` / 收口读点之前：那些都不该在"第二条 guest 线程还在跑"时执行。
    // ① 三段式 `releaseAll`（照 `audio.cpp:1451-1466`）：它会写 guest 可见的 CS 字段 ⇒ 必须在令牌里。
    //    必须先放开主线程持有的锁：回调可能正阻塞在同一把锁上（`fptc` 的 `EnterCriticalSection`），
    //    不放 ⇒ `stop()` 等 10 s ⇒ `std::_Exit(6)`。★ `cs_table` 在 `init()` 里已断言非空。
    {
        const bool held = guestToken().heldByCurrentThread();
        if (!held) guestToken().acquire();
        cpu_.cs_table->releaseAll(cpu_, cpu_.shim.thread_id);
        if (!held) guestToken().release();
    }
    // ② `YieldGuard` 包 `stop()`：主线程若持令牌等 join，回调拿不到令牌就跑不完（死锁）。
    //    10 s 上界超时由服务自己打印完整诊断 + `std::_Exit(6)`（设计接受的退出码）。
    {
        GuestToken::YieldGuard yield(guestToken());
        winmm_.stop();
    }
    // ②' 收口补判（P4 · C-2；设计 §1.6 / p4a-review §5）：主循环若是因 `--time-limit` / `--until` /
    //    quit / 控制层先退出，而失败发生在 `stop()` 的 join 期间，块边界的 `failedFast()` 就没机会读。
    //    ★ 仍然**只看无锁快照**：`failedFast()` 命中后才进冷路径 `failed(&why)`（C0-2）。
    //    ★ 只覆盖"本来会判绿"的结局（`r.ok()`）：已有非正常停因不覆盖（⛔ 不改 `--time-limit` /
    //      `--until` / `--max-insns` / 控制层的 detail 文本）。`kill` 返回 12 / `start_refused`
    //      **不会**让 `failed_` 置位 ⇒ 不会在这里被误停。
    if (winmm_.failedFast() && r.ok()) {
        std::string why;
        (void)winmm_.failed(&why);
        r.reason = AotStop::Unimplemented;
        r.detail = "winmm 定时器线程失败（收口时才发现）：" + why;
    }
    // ②'' `start_refused`（P4 · C-2；设计 §1.6 / gap §4.1 S13）：服务起不来 ⇒ `setEvent` 返回 0，
    //    引擎按 `0x4D5ED5` 立即 `NotifyEndOfStream`，**run 仍可正常结束**（⛔ 不误停）。
    //    收口只在 detail 里补一行 `winmm: unavailable（…）`；成功起过服务（或没人 arm）不加。
    //    ★ 追加而不是覆盖：`--time-limit` / `--max-frames` 等原有 detail 文本保持在前。
    {
        const std::uint64_t refusals = winmm_.startRefusals();
        if (r.ok() && refusals != 0 && !winmm_.everStarted()) {
            const std::string note = "winmm: unavailable（timeSetEvent 被拒 " +
                                     std::to_string(refusals) + " 次；服务未启动）";
            if (r.detail.empty()) {
                r.detail = note;
            } else {
                r.detail += "；" + note;
            }
        }
    }
    // ③ 服务接管后旧协作式表在 AOT 恒空（唯一 push 点在 `shimTimeSetEvent` 的服务分叉之后不可达）。
    //    非空 / id 前移 = 有第二条路径在写 ⇒ 响亮收口（⛔ 不静默 warn）。
    //    ★ 回退时 `cpu_.winmm == nullptr`（一行 `cpu_.winmm = nullptr`）⇒ 这一整块不判，旧边界照旧。
    if (cpu_.winmm != nullptr) {
        if (!cpu_.shim.timers.empty() || cpu_.shim.next_timer_id != 1) {
            r.reason = AotStop::Unimplemented;
            r.detail = "winmm 服务已接管，但旧协作式定时器表不是空表（timers=" +
                       std::to_string(cpu_.shim.timers.size()) +
                       "，next_timer_id=" + std::to_string(cpu_.shim.next_timer_id) +
                       "）⇒ 有第二条路径在写";
        }
        // 反向断言：接线只能指向本宿主这一个服务（`nullptr` 是显式回退，不算错）。
        if (cpu_.winmm != &winmm_) {
            r.reason = AotStop::Unimplemented;
            r.detail = "winmm 服务的接线在运行中被改到别的对象（cpu_.winmm != &winmm_）";
        }
    }
    // ★ A′：收口时 `cpu_` 已经是 lifted 侧的最终现场（`%st` 别名）⇒ 不需要回搬。
    // ★ 窗口 profile：配方只写了 `profile_begin` 而没写 `profile_end`（或 run 在窗口中途收口）
    //   ⇒ **照样打表 + 关闸门**（⛔ 不静默丢数据；与解释器"未闭合也打印"同口径）。
    //   ★ 收口时还开着 ⇒ 先打**一行** stderr（需求单「设计」第 2 条：未闭合在 run 收口打一行 warn；
    //     与解释器 `machine.cpp` 的 `[profile-window] ⚠ … 未闭合 …` 同义）。⛔ stdout 不动；
    //     只在真开着窗口时打一次（不是周期输出）。措辞点名 AOT 臂 + 自动收口，便于归因。
    if (win_.on) {
        std::fprintf(stderr,
                     "[aot] ⚠ profile 窗口 \"%s\" 未闭合（运行收口）⇒ 自动收口并打印（差一段就是漏账）\n",
                     win_.label.c_str());
        endWindow();
    }
    // ★ 关窗 / ESC 的收口（设计 v2 §4.1 / `design-review.md` §2.2 C）：观察点已经由
    //   `noteHostStopIfRequested` 写进 `cpu_`（Present 后 / 消息泵后）。这里只把**控制层原因**
    //   与**逐字旧 detail** 落回结果：
    //   · `stop_why == kPresenterWindowClosedWhy` 是"普通关窗"的指针标识（唯一一份 inline 字面量）；
    //   · `host_stop_reason` 非空 ⇒ 控制层在暂停期间关窗 / ESC ⇒ `bye.reason:"window-closed"`。
    //   同时抹平 lifted 停机出口的 `（lifted 停机出口 @ …）` 后缀，保住旧文本。
    if (cpu_.stop_why == kPresenterWindowClosedWhy) {
        if (cpu_.host_stop_reason != nullptr) {
            r.host_stop_reason = cpu_.host_stop_reason;
            r.detail = "control: 暂停期间的关窗 / ESC（宿主 stop）";  // 逐字旧文本
        } else {
            r.detail = kPresenterWindowClosedWhy;  // 逐字旧文本
        }
    }
    r.ea = cpu_.eip;
    r.insns = cpu_.insns;
    r.frames = presenter_.frameCount();
    // ★ `--profile`：本轮墙钟长度（只给 `dispatch-top:` 的"占墙钟 x%"用；⛔ 不参与任何判据）。
    if (prof_.on) {
        prof_.wall_ms =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - wall_start).count();
    }
    // ---- D28 的新增读数：派发表（开放寻址）的**探测分布**（probes avg / max / cap / load factor）----
    // ★ 为什么落在这里：既有那行 `table : …` 在 `aot_host.cpp`（本轮改动面不含它）⇒ 新读数由
    //   `aot_dispatch.cpp` 自己出、在这里打；`printProbeLine` 只读计数器，⛔ 不影响停机判据。
    // ★ **启动细节门**（2026-11-27 默认档清理）：`probe` 的 cap / load / build_max 是"表怎么建的"
    //   静态读数，`table :` 已经给了本轮的 entries / lookups / hits / misses ⇒ 只在
    //   `--log-level info` 及以上打。缺省 warn ⇒ 默认档不再多这一行（⛔ 不改任何计数）。
    if (logConfig().level >= LogLevel::Info) printProbeLine(stdout);
    if (r.reason == AotStop::None) {
        // ★ 解释器里这一档是**静默缝**（`RunResult::ok()` 为假 ⇒ 退出码 2 但摘要写 `stop: none`）；
        //   本臂把它变成一条点名的响亮错（⛔ 不给"没原因"留门）。
        r.reason = AotStop::Unimplemented;
        if (r.detail.empty()) r.detail = "执行循环退出但没有停因（宿主内部不一致）";
    }
    // ★ **S2 生命周期 · end**（与解释器 `machine.cpp:1854` 同口径）：关闭 SDL 设备 / 回填 WAV 大小；
    //   此后不再写 guest。★ 与入口的 `begin()` 成对：本函数中"生成物在场"之后的路径只有这一个出口。
    //   ⚠ 取"现在"= 收口这一刻的读数（`present` 行的 tail 之类）不依赖它；⛔ 不要把 `end()` 挪到
    //     `printRunSummary` 之后 —— 摘要里的 `audio     :` 一行读的是**同一份** stats，先 end 再打
    //     才能让 `device=` / `dump=` 反映"这一轮真的开了什么"（统计值不受 end 影响）。
    audio_.end();
    // ★ run 结束：关掉违规计数。⚠ 计数本身**保留**（摘要还要读），只是之后的宿主侧析构 / 收尾
    //   不再算进本轮账 —— 与解释器 `machine.cpp:1879` 同一个落点、同一条理由（`audio_.end()` 之后，
    //   因为 `end()` 自己还会走 shim / 容器访问）。★ 与入口的 `arm()` 严格成对：本函数中
    //   "生成物在场"之后的路径只有这一个出口（`audio_.end()` 也只有这一处）。
    //   ⛔ 缺省档同样调用（`disarm()` 只关一个 bool，无输出、不改任何读数）。
    guestToken().disarm();
    // ★ 收口补算最后帧 hash（`[present-readback]` Phase A；1 次/run，⛔ 不是周期性输出）：
    //   惰性化之后 `lastHash` 可能还没算（上一帧按 needs 谓词跳过了回读）⇒ 在摘要打印前补一次，
    //   让 `present : … lastHash=` 仍然是"这一帧"，⛔ 不是 0x0 的假读数。
    //   失败（target-base 不匹配 / 回读失败）只在 presenter 里 warn 一次 ⇒ 摘要打 `lastHash=0x0`
    //   表示**没算**（⛔ 不是旧值）。写回 guest 后缓冲这一副作用已被 R3 接受（`present.h` 的注释）。
    if (presenter_.hasLastFrame() && !presenter_.hasFrameHash()) {
        std::string hash_err;
        (void)presenter_.captureLastFrameHash(gpuRaster(), &hash_err);
    }
    // ★ 摘掉 Present 闸门：下一轮 `run()` 可能不带控制层（⛔ 留一条指向旧 Control 的回调）。
    presenter_.setPresentGate(nullptr, nullptr);
    return r;
}

}  // namespace aot
}  // namespace lift
