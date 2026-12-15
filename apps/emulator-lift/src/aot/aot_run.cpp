// emulator-lift · Shape A / T2b：**AOT 执行循环**（`AotHost::run`；**没有块边界宿主事件泵**）
//
// ★ 复刻范围 = T2 §1.4 的**五件 guest 语义**（⛔ 不复刻 profiler / trace / watch / 块计时；
//   `guestToken()` 只接了每轮 `arm`/`disarm` + Phase-0 读数，**没有**每块持令牌 —— 见下面"已知偏差"）：
//   ① `eip → 派发表项`（lifted）、`eip → lift_shim`（shim 桩）、两者都不是 ⇒ **响亮停**；
//   ② 两个合成 EA（`0x7FFEF008` 续延 / SEH 派发）；⛔ 块边界**没有定时器触发**（P4 起定时器
//      回调在 winmm 服务的第二上下文里跑，`AotWinmmRunner` 认它自己的返回点）；
//   ③ 按**与解释器同一张表**（T2 §2.2）归类停因；
//   ④ `insns` 由 `lift_tick` 记账（`X86::insns`，与解释器同一份语义；D2）；
//   ⑤ 时钟 = **墙钟**（`Clock` 唯一档；⛔ 没有虚拟时钟 / `--real-time` 开关）。
//   ★ 另有两条**默认档就改写 guest 状态**的 EA 钩子（T2 §1.2 #14）：`0x4BA718` 把 EAX 置 0
//     （recovery：默认绕过、**没有开关**）—— 不实现它 boot 会弹 MessageBoxA 并挂住。
//     ⚠ 判定已不在块边界：它们改成固定 EA 的 IR 注入（`aot/host_hook.cpp`，见该头注）。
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
//     ★ **外部停（插件 `ctx.quit` / `ctx.exit`）/ `--time-limit` / 音频 feeder 失败 / winmm 回调失败**
//       同样只在 **Present 观察点**（`aot_host.cpp` 的 `presentGateThunk`）生效，不在块边界：
//       有 Present 的循环延迟 ≤ 一帧；**既不 Present 也不读消息的循环没有观察点**（设计 §3.5）⇒
//       这几条永远不会被观察到，只能靠 guest 自己退出 / 进程被杀。⛔ 不要为了"兜底"把它们加回块边界。
//     ⚠ **语义位移（2026-12-10 起，已接受）**：这几类停因的 `stop @ <EA>` 从"下一个块边界"变成
//       "Present 所在 shim 的返回现场"（实测 `00498AE4`），`frames` 可能 +1。`AGENTS.md §12.6` 的
//       语义指纹含这两项 ⇒ 改动前的停因读数（`plugin: quit` / `time-limit` / 服务失败）不再逐位可比。
//     ⛔ 不要为"窗口假死"把泵加回块边界：`tools/test/aot-boundary-shape.test.mjs` 钉住它。
// ★ 本文件的诊断开关读 getenv（`LIFT_AOT_SHIM_TRACE`）；MSVC 口径里那是 deprecated 警告，不是问题。
#include "aot/aot_host.h"

#include <algorithm>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "aot/aot_dispatch.h"
#include "aot/host_hook.h"   // `resetHostHookState`：固定 EA 的宿主钩子（skip-logo / recovery）按轮状态
#include "aot/seh_boundary.h"  // S4b：`pumpSeh` 边界判据的可测三态（`tests/seh_boundary.cpp` 直驱）
#include "core/engine_marker.h"  // `kEngineSingletonGlobal`（engine 单例槽；现场只**读**它）
#include "core/exec.h"           // `dumpGuestStack`（guest 栈快照；与 guest fault 报告同一份实现）
#include "core/lift_instrument.h"  // `LIFT_INSTRUMENT`：每派发 / 每 shim 仪器的编译期门
#include "core/log.h"       // `--log-level`（缺省 warn）：闸 `probe` 这类启动细节
#if LIFT_DEV_CONTROL
#include "win32-obj/control.h"  // Control（PIMPL 门面：⛔ 不含 beast / nlohmann / guest 头）
#endif
#include "core/lift_dev_control.h"  // `LIFT_DEV_CONTROL`：块边界 dev 闸门的编译期开关（记录项 4）
#include "core/fault_state.h"  // guest fault 现场（AOT 没有 Machine；只登记 / 清除，零周期输出）
#include "core/guest_token.h"  // Phase-0 的 `arm()`（与解释器 `Machine::run` 同一个单例）
#include "host/age_insn_profile.h"  // `--age-profile`：帧桶边界（缺省关 ⇒ 每帧一次 bool 判定）
#include "win32-obj/host_stop.h"  // `kPresenterWindowClosedWhy` / 收口对 `host_stop_reason` 的识别
#include "win32-shim/kernel32_file.h"  // `vfsTimingFrameBoundary`（`LIFT_VFS_TIMING=1` 的帧边界；缺省 no-op）

namespace lift {
namespace aot {
namespace {

// ★ recovery 的绕过判定点（`kRecoveryCheckEa` = `0x4BA718`）：**默认绕过、没有开关**（恒开）。
//   它是 `sub_454730` 的返回地址（块起点）：EAX = "$$AGE.TMP 能不能打开" ⇒ 置 0 = "打不开" = 上次
//   正常结束 ⇒ `cmp eax,1` 为假 ⇒ 走 0x4BA856 干净返回，**永不到 0x4BA825 的 MessageBoxA**。
//   ★ 实现已迁到固定 EA 的 IR 注入（`aot/host_hook.cpp`：`bb_4BA718` 块入口的
//     `call @lift_host_hook(0, %cpu)`）；常量在 `core/aot_hook_ea.h`（**唯一一份**：生成器也读它，
//     保证这个 EA 留在派发边界上）。⛔ 块边界不再做这个判定。
//   ★ 这个常量**只对 D1 pin 住的那一份 exe** 成立 —— 换 exe 会在 `loadImage` 就被 pin 拦下。

// 控制层 `resume --for-*` 的重停谓词轮询节流（`watching()` 的 atomic 读不必每块取时）。
// ★ `--time-limit` 已搬到 Present 观察点（每帧判一次）⇒ 这个常量**只服务 dev 控制层**（OFF 档整块不编）。
#if LIFT_DEV_CONTROL
constexpr std::uint64_t kCheckStride = 4096u;
#endif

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

// ★ 诊断开关（**默认关、零成本**；存在即开，与 `LIFT_FRAME_TRACE` 同口径）：
//   `LIFT_AOT_SHIM_TRACE=1` ⇒ 每次走 `lift_shim` 打一行 `[aot-shim] …`（module!name / 桩 EA / insns）。
//   为什么需要它：与解释器臂的 `--trace-shims` **同一种行**，两条臂的 shim 序列可以直接对齐
//   ⇒ "在哪一次导入调用上分叉"是**读数**，不是猜。
bool shimTraceOn() {
    static const bool on = std::getenv("LIFT_AOT_SHIM_TRACE") != nullptr;
    return on;
}

// =====================================================================================
// ★ 2026-12-14 · **派发环**（`AMAYUI_DISPATCH_RING`）—— "EA 不是可派发项"场景的现场
// =====================================================================================
// 起因（用户 2026-12-14 的不可复现事故）：`out-user`（产品档，`LIFT_INSTRUMENT` /
// `LIFT_DEV_CONTROL` / `LIFT_WATCH_BUILD` 全 OFF）上 `stop : decode-error @ eip=00419261`，
// 而 `0x419261` 是 `sub_419260` 的第二条指令（脚本 VM `opcode 0x96` 的 handler +1）：静态审计
// （`.tmp/ea419261/plan.md`）证明全镜像 0 命中、表项只有 plain `offset sub_419260`
// ⇒ **guest 状态在此之前已被写坏**，只剩"谁把这个 EA 交回 trampoline"这一个未知。
// 那棵树里没有任何派发证据面 ⇒ 本诊断**不挂 `kInstrument`**：产品档也编、也默认开。
//
// 成本纪律（这是热路径）：每块 **4 次 store + 2 次 load + 一次索引自增**（`kDispatchRingSize` 是 2 的幂 ⇒
// `&` 取模）；⛔ 无 `std::string` / 锁 / 分配 / 取时。关掉（`{ea, src, ebx, esp}` 一个字节都不写）。
// 输出纪律（`AGENTS.md §12.8-3`）：**只在停机点打一次**，⛔ 不是周期输出。
bool dispatchRingEnabled() {
    // ★ 按进程读一次（与 `shimTraceOn` 同口径）：缺省 **ON**（= 产品档默认开），只有显式的 `0` 关。
    //   为什么要留关的开关：0 成本是不可能的（每块 2 次 store），A/B 必须能把它们拿掉。
    static const bool on = [] {
        const char* v = std::getenv("AMAYUI_DISPATCH_RING");
        if (v == nullptr) return true;
        return !(v[0] == '0' && v[1] == '\0');
    }();
    return on;
}

// ★ 现场里的一个槽锚（`.lst`）：`engine + 0xA52F4` = 脚本 VM `opcode 0x96` 的 handler 槽。
//   依据：`0x415DF6` 起 `rep stosd` 把 `0xA509C` 起 **0x400 项**（1024）的 `opcode → handler`
//   表全装默认 handler；`0x416470` 的 `mov [esi+0A52F4h], offset sub_419260` 写这一格
//   （`0xA509C + 4*0x96 = 0xA52F4`）。
//   ⛔ 这个常量只用于**打印那个槽的值**：不声称"它本来就该是 0x419260"（那是静态审计的问题，
//     不是本诊断的判据 —— 现场只给读数）。
constexpr std::uint32_t kOpcodeHandlerSlotOffset = 0x000A52F4u;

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
    // ★ **先看 Present 观察点的 pending**（外部停 / `--time-limit` / audio / winmm 服务失败）：
    //   那几条的归因在 `observePresentStop` 里已经按旧块边界的口径定死（含 `plugin_exit_code`），
    //   ⛔ 不要让下面三条判据再改写它（shim 自己的 `stop_why` / `hostStopReason` 会把停因说成别的）。
    if (pending_stop_reason_ != AotStop::None) {
        r.reason = pending_stop_reason_;
        r.detail = pending_stop_detail_;
        r.plugin_exit_code = pending_stop_plugin_exit_code_;
        return;
    }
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
// 块边界的两个合成 EA（① 续延 / ③ SEH；定时器 ② 已随 P5 删除）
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

    // ---- ③ SEH / C++ EH 派发（**只在块边界推进**；真源 `machine.cpp:1346-1355`）----
    //   ★ P5：原来的「② 定时器返回点」已删 —— 定时器回调在 winmm 服务的第二上下文里跑
    //     （`AotWinmmRunner` 认它自己的返回点），主线程不再识别那个返回点 EA。
    if (seh_.busy()) {
        // ★ S4b / ⑤-1 → sync-SEH（`REQ-01M9V0ENYTWBNYF4HTQW875CNJ`）/ M1：
        //   status 3 逃出同步调用时，`proto::callGuestSync` **没有** pop 帧登记，而是按 depth
        //   `retainSyncFramesForSeh()` 保留整链（展开期间 `pumpSeh` 的边界判据要看到那条哨兵槽）。
        //   ⛔ **不在 `seh_.busy()` 转 false 时 pop**：那只表示 SEH 状态机层收口（`ContinueExecution`
        //   后 guest 回调可能还在跑、可能再抛第二次 SEH）。保留帧活到哨兵被派发
        //   （`shimGuestSyncReturn` 分类停）或 run reset。
        //   pending / resolved / no-pop 的**决策**是纯函数 `aot::sehPumpStartsEpisode` /
        //   `aot::sehPumpSettlement`（`aot/seh_boundary.{h,cpp}`；CTest `seh-boundary` 直驱，
        //   见复审 M1）。这里只按决策调用 `noteSyncSehPending/Resolved`；`settle.pop_retained`
        //   按合同恒 false ⇒ 本函数没有 pop 调用。
        //   ⚠ 诚实边界：这**两行调用点**仍是 code-review 面（pure 夹具证明决策逻辑会红，
        //     不证明调用点没被删）。
        if (sehPumpStartsEpisode(seh_.busy())) calls_.noteSyncSehPending();
        const Pump p = pumpSeh(r);
        const SehPumpSettlement settle =
            sehPumpSettlement(p == Pump::Handled, seh_.busy(), p == Pump::Stop);
        if (settle.mark_resolved) calls_.noteSyncSehResolved();
        (void)settle.pop_retained;  // 恒 false：保留链不在这里注销（合同见 seh_boundary.h）
        return p;
    }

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
        if (calls_.active()) {
            // ★ AOT v13 / S4a（设计 §13.3.4）：判据改用**帧登记**（⛔ 不再从 esp 往上扫栈）。
            //   旧帧（`start()`）的槽里是 `kContinuationEa`；**同步调用帧**的槽里是桩页发号的
            //   **哨兵**（不是同一个值）⇒ 只有登记能让两类帧走同一条判据，并顺带校验
            //   "登记的边界槽没有被改写"（旧扫描做的也正是这件事）。
            // ★ S4b：判据本体提成纯函数 `aot::sehBoundaryOf`（`aot/seh_boundary.{h,cpp}`；
            //   CTest `seh-boundary` 直驱 —— 游戏路由到不了这里，见 `seh-route.md`）。
            //   这里只做"三态 ⇒ 两条响亮停"的映射，⛔ 两个 detail 文案 / 成功赋值逐字不变。
            std::uint32_t boundary = 0;
            std::uint32_t expect = 0;
            const SehBoundaryKind sb =
                sehBoundaryOf(mem_, calls_, layout_.stack_top, &boundary, &expect);
            seh_guest_boundary_ = boundary;
            if (sb == SehBoundaryKind::SlotMismatch) {
                char buf[320];
                std::snprintf(buf, sizeof(buf),
                              "guest 异常发生在 GuestCallStack 回调里，但登记的边界槽 0x%08X 里的值"
                              "不是 0x%08X（栈被改写？%s）⇒ 无法证明展开不跨宿主帧 ⇒ 本线不支持",
                              boundary, expect,
                              calls_.currentApi() ? calls_.currentApi() : "?");
                r.reason = AotStop::UnhandledException;
                r.detail = buf;
                seh_.reset();
                seh_guest_boundary_ = 0;
                cpu_.running = false;
                return Pump::Stop;
            }
            if (sb == SehBoundaryKind::NoBoundary) {
                r.reason = AotStop::UnhandledException;
                r.detail = std::string("guest 异常发生在 GuestCallStack 回调里，但没有登记的边界槽（") +
                           (calls_.currentApi() ? calls_.currentApi() : "?") +
                           "）⇒ 无法证明展开不跨宿主帧 ⇒ 本线不支持";
                seh_.reset();
                cpu_.running = false;
                return Pump::Stop;
            }
        }
        // ★ P5：旧的「定时器帧 SEH 边界」分支已删 —— AOT 主线程不再铺定时器帧
        //   （服务在第二上下文里跑，那条线程有自己的 `Seh` 与边界）。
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
                              s.esp, seh_guest_boundary_, "GuestCallStack");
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

// =====================================================================================
// 执行循环
// =====================================================================================
AotRunResult AotHost::run(const AotRunOptions& opts) {
    AotRunResult r;
#if !LIFT_DEV_CONTROL
    // ★ 产品档：`--until` / `--max-insns` 的解析器不存在（未知参数 + exit 2）⇒ 这两格必须恒 0。
    //   字段留在 `AotRunOptions` 里只是为了两种档的结构体形状相同（零成本）；⛔ 不要从别处写它们。
    assert(opts.until_ea == 0 && opts.max_insns == 0);
#endif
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
    calls_.reset();  // 与 seh 同口径：一次 run 的嵌套回调 / sync-SEH 保留链状态不跨 run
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
    // ★ Present 观察点的**本轮输入**（`presentGateThunk` / `observePresentStop` 只读这些成员 ——
    //   `present()` 拿不到 `AotRunOptions`）。同一台宿主可以跑多轮 ⇒ 每轮重新赋值。
    //   ★ `pending_stop_*` 也在这里清：它是"上一轮没消费完的停因"不许漏进这一轮的唯一防线。
    present_stop_requested_ = opts.stop_requested;
    present_stop_source_ = opts.stop_source;
    present_stop_code_ = opts.stop_code;
    present_stop_detail_ = opts.stop_detail;
    present_time_limit_sec_ = opts.time_limit_sec;
    pending_stop_reason_ = AotStop::None;
    pending_stop_detail_.clear();
    pending_stop_plugin_exit_code_ = 0;
    cpu_.shim.max_frames = opts.max_frames;
    // ★ 时钟 = 墙钟（`Clock` 只有这一个档；⛔ 没有 `--clock=` 开关）。
    resetDispatchStats();
    // ★ `LIFT_AOT_SHIM_TRACE` 的 static bool 在 run 开头抄一份给 runtime 库（`[aot-shim]` 行与
    //   `lift_clock_ms_direct` / `lift_peek_direct` 的 trace 回退都读它；runtime 库不能反向依赖
    //   这里的 static）。★ OFF 档恒 false（`kInstrument &&`）⇒ 消费方整段编译期消失。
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
    // ★ P2 §3.2：本线程那份 `DispatchStats` 的引用**在循环外取一次**（TLS 访问 7.18e8 次 → 1 次/轮）。
    //   `resetDispatchStats()` 刚把这个对象清过 ⇒ 取引用与清账的先后无关（同一个对象）。
    //   ⛔ 不要在循环里传 `dispatchStatsRef()`（那等于没改）；它必须活过整个循环。
    DispatchStats& dispatch_stats = dispatchStatsRef();
    callResumes_ = 0;
    // ★ `--profile`（缺省关）：清空上一轮的账 + **启动时**跑一次已知长度的忙循环校准机器频率。
    //   ⛔ 关档时这一行都不执行（`beginProfile` 不被调用 ⇒ `prof_.on == false` ⇒ 采样点全是死代码分支）。
    //   ★ 代价：开档时多花 ~60 ms（校准忙循环）；它发生在 `wall_start` 之前，**不进** `run()` 的墙钟，
    //     但 `frame-ms` 的 `t_ms` 是"自进程启动" ⇒ 开档的 `t_ms` 含这 ~60 ms（读数时记住这一点）。
    if (opts.profile) {
        beginProfile();
    } else {
        // ★ 关档必须是**真的**关：清空上一轮可能开过的采样账。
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
    // ★ `--skip-logo`：宿主钩子的**按轮**状态（语义 = `AotRunOptions::skip_logo`）。
    //   钩子本体已迁到固定 EA 的 IR 注入点（`aot/host_hook.cpp`：`bb_4BA718` / `bb_4BAA33` 的块入口
    //   发 `call @lift_host_hook`）⇒ 这里只按轮清 latch + 写开关。同一台宿主的 `run()` 可以被调多次
    //   ⇒ 保证"第二轮不会假装命中过"。recovery 恒开、没有开关（`resetHostHookState` 只写 skip_logo）。
    resetHostHookState(opts.skip_logo);
    // ★ `--no-clipboard`：只关 `profile_end` 的系统剪贴板写入（按轮重置，与 skip-logo 同段）。
    clipboard_enabled_ = !opts.no_clipboard;
    // ★ 逐帧 `[frame] n=<帧号>` 读数（D）：**opt-in**，闸门 = `--frame-log`（**只**这个 flag；
    //   `--profile` 有自己的 `frame-ms:` 逐帧行，⛔ 不再顺带产 `[frame]`）。
    //   Present 只可能由**shim** 触发（生成物里没有 inline 的 `lift_shim` 调用；
    //   `rg lift_shim src/aot/lift_gen_emit.cpp` = 0）⇒ 打点在下面 shim 分支里、`lift_shim` 返回之后
    //   （在 `!cpu_.running` 之前 —— `--max-frames` 恰好在 Present 里置停时那一帧不能丢）。
    //   ★ 为什么缺省关：行数 = 帧数（300 帧 ⇒ 300 行，占默认 stdout 的 78%），而它只是**画面序列**读数
    //     （"在动 / 卡住同一帧"），不是判据。
    const bool frame_log_on = opts.frame_log;
    // ★ **帧体的唯一门**（设计 §2.2）：把"有没有人要帧读数"外提成一次 bool（每 shim 一次 load+branch），
    //   帧体本身仍在 shim 分支里、仍在 `!cpu_.running` 之前（末帧读数不能丢）。
    //   ⛔ 不要把它搬到块顶（那是每派发 ×14.2 次检查 = **计数回归**，设计 §2.3）。
    //   ★ 必须含 `lift::vfsTimingOn()`：漏了它就是**静默失效**的诊断。
    //   ★ 不含 `opts.max_frames`：§2.1 之后 --max-frames 的权威在两条 Present shim 里。
    //   ★ 存成**成员**（`frame_readout_wanted_`）而不是循环里的局部量：窗口 profile 可以由插件 /
    //     控制层在**运行中**开（`beginWindow`）⇒ 那里会把它置 true。循环里每 shim 只读这一个 bool。
    //   ★ OFF 档整段 `if constexpr` 消失（连 `vfsTimingOn()` 都不调）。
    if constexpr (lift::kInstrument) {
        const bool frame_watch = frame_log_on || prof_.on || win_.on || frame_prof_.on ||
                                 lift::ageInsnProfileActive() || lift::vfsTimingOn();
        frame_readout_wanted_ = frame_watch;
    }
    // ★ shim 名字解析（`--profile-slow-frames` 的具名行用）：只在**慢帧保存时**被调（⛔ 不在热路径上）。
    //   与窗口 profile 的具名行同一份格式（`module!name`），唯一差别是这里按 id 查一次注册表。
    const ShimNameFn frame_shim_name = [this](std::uint32_t id) { return shimDisplayName(id); };
    std::uint64_t logged_frames = presenter_.frameCount();
    auto logPresentedFrames = [&]() {
        const std::uint64_t n = presenter_.frameCount();
        if (n == logged_frames) return;
        // ★ `--age-profile`（缺省关）：**帧桶边界** —— 把这一帧逐 (脚本, opcode) 的计数 / 间隔
        //   落盘，并丢弃跨帧区间（计 residual）。`t_ms` 与 `--profile` 的 `frame-ms:` 同一个尺
        //   （`profileProcessMs`）；关档时这里只是一次 relaxed atomic 判定。
        if (lift::ageInsnProfileActive()) {
            lift::ageInsnProfileFrame(n, profileProcessMs(), cpu_.insns);
        }
        // ★ 诊断（`LIFT_VFS_TIMING=1`）：**帧边界** —— 把这一帧里 `CreateFileA` 的分段计时收成一组。
        //   为什么在这里：shim 里读不到帧号，而"装载帧 vs 点击帧"的对比必须有帧边界；
        //   关档时它是一次静态 bool 判定（不取时、不记账）。
        lift::vfsTimingFrameBoundary(n);

        // ★ 窗口 profile 的 `present` 子桶（⊂ shim；**零额外成本** —— `presentBreakdown()` 本来
        //   就一直在计时）。⚠ 一次 shim 里多次 Present 时只有最后一帧的拆分（只增计数）。
        if (win_.on) win_.notePresent(presentBreakdown(), n - logged_frames);
        if (n == logged_frames + 1) {
            if (frame_log_on) {
                std::printf("[frame] n=%llu\n", static_cast<unsigned long long>(n));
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
            // 一次 shim 里发生了多次 Present（正常是 1 次）：如实打出帧号区间与次数，⛔ 不冒充逐帧。
            if (frame_log_on) {
                std::printf("[frame] n=%llu..%llu（一次 shim 里 %llu 次 Present）\n",
                            static_cast<unsigned long long>(logged_frames + 1),
                            static_cast<unsigned long long>(n),
                            static_cast<unsigned long long>(n - logged_frames));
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
    // ★ **Present 观察点**（外部停 / `--time-limit` / audio / winmm 服务失败）：**无条件装**
    //   （产品档也装 —— 前三条是产品面停因，不是 dev 控制面）。`present()` 在 sink / dump 之后
    //   回调它；位置只在 `present.cpp`（⛔ 不在这里另找时机）。收口时摘掉。
    presenter_.setPresentGate(&AotHost::presentGateThunk, this);
    // ★ **派发环 + 一次性现场**（`AMAYUI_DISPATCH_RING`；见文件头那段）：按轮复位 + 装接缝。
    //   ① 环按轮清零（同一台宿主可以跑多轮 ⇒ 上一轮的环不许漏进这一轮）；
    //   ② `liftDynPendingEa` 清零（上一轮留下的标记会让这一轮的第一格 `src` 归因错）；
    //   ③ 接缝 `lift::liftDispatchDump`：`lift_abi.cpp` 的 proto 面响亮停回调到这里
    //      （与 `liftDynLookup` 同一个"函数指针而不是直接依赖"的口径 —— 见 `lift_abi.h`）。
    //      ⛔ 产品档也装：这就是本单要的"OFF 构建也能采到现场"。
    dispatch_ring_next_ = 0;
    dispatch_ring_written_ = 0;
    dispatch_dump_done_ = false;
    dispatch_ring_on_ = dispatchRingEnabled();
    last_shim_id1_ = 0;
    last_shim_next_ = 0;
    last_shim_module_ = nullptr;
    last_shim_name_ = nullptr;
    last_shim_stub_ea_ = 0;
    lift::liftDynPendingEa.store(0, std::memory_order_relaxed);
    lift::liftDispatchDump = &AotHost::dispatchDumpThunk;
    lift::liftDispatchDumpCtx = this;
    // ★ 2026-12-14（guest fault 现场）：同一个环挂到 **guest fault 报告末尾**（信号上下文；
    //   快照实现见 `aot_host.h` / 下面的 `dumpDispatchContextOnFault`）。⛔ 产品档也装。
    lift::liftDispatchFaultDump = &AotHost::dispatchFaultDumpThunk;
    lift::liftDispatchFaultDumpCtx = this;
#if LIFT_DEV_CONTROL
    if (control_ != nullptr) {
        // ★ **冻结最后呈现帧的像素副本**（`REQ-01M7JAGEKMYWWQPMWGV01Y1FNQ`）：唯一产品调用点。
        //   ⛔ **不要**派生成"装了 Present 闸门"（闸门产品档恒装 ⇒ 会让每帧静默背上 3.7 MB）；
        //   这里的条件仍是"有控制层"（只有控制层会要 `screenshot` 的像素副本）。
        //   ⛔ `--dump-frame` 不走副本（它是"当场写"的独立对照）。
        presenter_.setFreezeFrame(true);
    }
#endif
    // ★ 起点：`cpu_.eip` 已经是 PE entry（`prepare` 设的）。★ A′ 之后 lifted 侧现场**就是** `cpu_`
    //   （生成物入口的 `%st` 由 `%cpu` 派生，P1a 起连参数都不再传）⇒ 不再需要把任何 `LiftRegs`
    //   抄进 `cpu_`。
    const auto wall_start = std::chrono::steady_clock::now();
    // ★ Present 观察点的 `--time-limit` 基准（墙钟；暂停按 `clock_.pausedTotalMs()` 扣掉）。
    present_run_start_ = wall_start;
    // ★ **AOT 产品臂不再有块边界宿主事件泵**（设计 v2 §3.1 / §4.1）：宿主事件只在
    //   Present 之后与消息读点（Peek/Wait/Get）观察；停因由 `noteHostStopIfRequested` 写进
    //   `cpu_`，收口拷进 `AotRunResult`。形状由 `tools/test/aot-boundary-shape.test.mjs` 钉住。
#if LIFT_DEV_CONTROL
    // ★ 控制层**重停谓词**（`resume --for-*`）的轮询节流（与上面同一个 kCheckStride 口径）：
    //   `watching()` 是一次 atomic load；只有真的武装了谓词才读 `steady_clock` / `frameCount`。
    std::uint64_t next_control_check = 0;
#endif
    // ★ P5：块边界**没有定时器块** —— P4 起 `timeSetEvent` / `timeKillEvent` 走 `WinmmTimerService`，
    //   回调在第二 guest 上下文里跑；主循环**没有**定时器表、不取宿主时钟判到期。
    //   形状由 `tools/test/aot-boundary-shape.test.mjs` 钉住（事件泵 / 定时器块都是禁用词）。
    // ★ 桩页判据的**一次减法**：取注册表自己的 page/slots（与 `byStubEa` 同一个来源，⛔ 不取 layout_）。
    const std::uint32_t stub_page = shims_.stubPage();
    const std::uint32_t stub_span = shims_.stubSlots() * 4u;
    std::uint32_t ea = cpu_.eip;
    // ★ 派发环的两个**每轮**局部量（见文件头的 `dispatchRingEnabled`）：
    //   `ring_on` = 本轮的开关（只读一次成员，热路径上是一次可预测的分支）；
    //   `ea_src` = "`ea` 由谁交回"（只在环开时维护；关档留在 `other`，没有读者）。
    const bool ring_on = dispatch_ring_on_;
    DispatchSrc ea_src = DispatchSrc::Other;
#if LIFT_DEV_CONTROL
    // ★ P2b-3：**prototype 故障注入 route**（只在 dev-control 档；默认不设 env ⇒ 一行都不执行）。
    //   `LIFT_PROTO_DABI_PROBE=<spec 文件>`：把起点 EA 换成 spec 的 `ea`，按 spec 写 guest 栈
    //   （`esp` / `ebp` / `+off=value`，off 相对 esp；`esp` 缺省 = 当前 esp - 0x400）。
    //   `after_insns = N`（缺省 0）= 先正常跑 N 条 guest 指令再注入 —— **必须**非 0 才能走
    //   `operator new` 的失败路径：CRT 的 `_malloc` 失败时会写 `errno`（`_errno` 要 TLS），
    //   而 TLS 由 guest CRT 启动代码初始化（我们从 PE entry 冷启动时没有）。
    //   用途 = 让 `bb_4E7D46` 的 D→D 站点真的可达（正常游戏流程里 malloc 不失败）。
    //   ⛔ 不是产品路径；P2b-6 的 fault 冷块落地后删。
    std::uint32_t probe_ea = 0;
    std::uint32_t probe_esp = 0;
    std::uint32_t probe_ebp = 0;
    std::uint64_t probe_after = 0;
    bool have_esp = false;
    bool have_ebp = false;
    bool probe_ebp_from_esp = false;
    bool probe_fired = false;
    std::vector<std::pair<long long, std::uint32_t>> probe_words;
    // ★ `mem_<hex> = v`：注入时写一个**绝对** guest dword（故障注入的全局量，如 CRT 的静态守卫）；
    //   `read_<hex> = 1`：注入时打一行读数（诊断，⛔ 不进判据）。
    std::vector<std::pair<std::uint32_t, std::uint32_t>> probe_mem;
    std::vector<std::uint32_t> probe_reads;
    if (const char* probe_spec = std::getenv("LIFT_PROTO_DABI_PROBE")) {
        if (std::FILE* pf = std::fopen(probe_spec, "rb")) {
            char line[256];
            while (std::fgets(line, sizeof(line), pf) != nullptr) {
                char* p = line;
                while (*p == ' ' || *p == '\t') ++p;
                if (*p == '#' || *p == '\r' || *p == '\n' || *p == '\0') continue;
                char* eq = std::strchr(p, '=');
                if (eq == nullptr) continue;
                *eq = '\0';
                std::string key(p);
                while (!key.empty() && (key.back() == ' ' || key.back() == '\t' || key.back() == '\r'))
                    key.pop_back();
                const unsigned long long v = std::strtoull(eq + 1, nullptr, 0);
                if (key.compare(0, 4, "mem_") == 0) {
                    probe_mem.emplace_back(static_cast<std::uint32_t>(std::strtoull(key.c_str() + 4, nullptr, 0)),
                                           static_cast<std::uint32_t>(v));
                } else if (key.compare(0, 5, "read_") == 0) {
                    probe_reads.push_back(static_cast<std::uint32_t>(std::strtoull(key.c_str() + 5, nullptr, 0)));
                } else if (key == "ea") {
                    probe_ea = static_cast<std::uint32_t>(v);
                } else if (key == "esp") {
                    probe_esp = static_cast<std::uint32_t>(v);
                    have_esp = true;
                } else if (key == "ebp") {
                    probe_ebp = static_cast<std::uint32_t>(v);
                    have_ebp = true;
                } else if (key == "ebp_from_esp") {
                    probe_ebp = 0;
                    have_ebp = false;
                    probe_ebp_from_esp = true;
                } else if (key == "after_insns") {
                    probe_after = v;
                } else if (!key.empty() && (key[0] == '+' || key[0] == '-')) {
                    probe_words.emplace_back(std::strtoll(key.c_str(), nullptr, 0),
                                             static_cast<std::uint32_t>(v));
                }
            }
            std::fclose(pf);
        } else {
            std::fprintf(stderr, "[probe] 打不开 LIFT_PROTO_DABI_PROBE=%s ⇒ 忽略\n", probe_spec);
        }
    }
    // 注入一次：合成 guest 调用帧（返回地址哨兵 + spec 的栈字），把 eip/esp/ebp 换掉。
    auto applyProbe = [&]() {
        if (probe_ea == 0 || probe_fired) return;
        if (!have_esp) probe_esp = cpu_.esp() - 0x400u;
        if (probe_after != 0 && cpu_.insns < probe_after) return;
        for (const auto& w : probe_mem) mem_.wr32(w.first, w.second);
        for (const auto& w : probe_words)
            mem_.wr32(static_cast<std::uint32_t>(static_cast<std::int64_t>(probe_esp) + w.first), w.second);
        cpu_.esp() = probe_esp;
        if (probe_ebp_from_esp) {
            probe_ebp = probe_esp;
            have_ebp = true;
        }
        if (have_ebp) cpu_.ebp() = probe_ebp;
        cpu_.eip = probe_ea;
        ea = probe_ea;
        // ★ 派发环（诊断）：这个 EA 是**注入**的 ⇒ `src=other`（⛔ 不冒充上一次块的 lifted next）。
        if (ring_on) ea_src = DispatchSrc::Other;
        probe_fired = true;
        std::fprintf(stderr, "[probe] P2b-3 fault-injection route: ea=%08X esp=%08X ebp=%08X"
                             " words=%zu after_insns=%llu (insns=%llu)\n",
                     probe_ea, probe_esp, have_ebp ? probe_ebp : 0u, probe_words.size(),
                     static_cast<unsigned long long>(probe_after),
                     static_cast<unsigned long long>(cpu_.insns));
        for (const std::uint32_t addr : probe_reads) {
            std::fprintf(stderr, "[probe] read %08X = %08X\n", addr, mem_.rd32(addr));
        }
        std::fflush(stderr);
    };
    applyProbe();
#endif  // LIFT_DEV_CONTROL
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
    //     `until_ea / max_insns` 对整轮 run 是常量 ⇒ 每派发省几次 load（旧形状每次都读）。
    //   · `audio_.enabled()` == `mode_ != AudioMode::Off`，而 `mode_` **只**在 `begin()`（在循环之前）
    //     与 `end()`（在循环之后）里被写（`audio.cpp` 的 Sdl⇒Off 回退也在 `begin()` 内）
    //     ⇒ 对整轮 run 是常量；Present 观察点读的是**同一份**（`present_audio_enabled_`）。
    //   ★ `--time-limit` / `stop_requested` 已不在边界上（Present 观察点每帧读一次成员）⇒ 没有外提项。
#if LIFT_DEV_CONTROL
    // ★ dev control（记录项 4）：`--until` / `--max-insns` 只在 ON 档存在；OFF 档解析器不认这两个参数
    //   ⇒ `AotRunOptions` 的这两格恒 0（下面的 `devBoundaryAfterPump` 也整块不编）。
    const bool has_until = opts.until_ea != 0;
    const std::uint32_t until_ea = opts.until_ea;
    const std::uint64_t max_insns = opts.max_insns;
#endif
    const bool audio_enabled = audio_.enabled();
    present_audio_enabled_ = audio_enabled;
    // =====================================================================================
    // ★ 块边界**外**的 dev-control 判定（记录项 4 / `.tmp/cleanup/boundary-design.md` §2.2）：
    //   控制层闸门 + `--until` / `--max-insns`。外提的理由：边界区间里只许有 guest 路由 /
    //   profile / 停机观察，dev 类逻辑放在循环外的 lambda 里（文本上不在边界区间内）。
    //   ★ 产品档（`kDevControl == false`）：两个 lambda 的体**整块不编**（`#if`）⇒ 不产生 `Control`
    //     符号引用（`control_ws.cpp` 不进 target），边界上只剩一条恒假分支。
    //   ★ ON 档的判定顺序 / 语义逐字不变：先「重停谓词」，再「置停标志」；`UntilEa`、`MaxInsns` 照旧。
    // =====================================================================================
    auto devBoundaryBeforePump = [&](std::uint32_t cur_ea) -> bool {
#if LIFT_DEV_CONTROL
        (void)cur_ea;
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
                    return true;
                }
                next_control_check = cpu_.insns + kCheckStride;
            }
            // ★ 置停可能发生在**上一个块边界之后**（Present 闸门里的 `quit` / idle / orphan）：
            //   块边界读一次 bool（`control_ == nullptr` 时连这一读都不付）⇒ 立即收口，⛔ 不再进下一块。
            if (control_stop_) {
                r.reason = AotStop::Stopped;
                r.detail = "control: quit";
                cpu_.running = false;
                return true;
            }
        }
#else
        (void)cur_ea;
#endif
        return false;
    };
    auto devBoundaryAfterPump = [&](std::uint32_t cur_ea) -> bool {
#if LIFT_DEV_CONTROL
        // ---- ③ `--until` / `--max-insns`（块边界；machine.cpp:1356-1363）----
        //   ★ lift-opt #5：`until_ea` / `max_insns` 外提到循环外（`opts` 是 const 引用）。
        if (has_until && cur_ea == until_ea) {
            r.reason = AotStop::UntilEa;
            return true;
        }
        if (max_insns != 0 && cpu_.insns >= max_insns) {
            r.reason = AotStop::MaxInsns;
            return true;
        }
#else
        (void)cur_ea;
#endif
        return false;
    };

    for (;;) {
#if LIFT_DEV_CONTROL
        // ★ P2b-3：probe 的**延时**注入点（`after_insns`）。放在 `[boundary-begin]` **之外** ——
        //   边界纯度（`tools/test/aot-boundary-shape.test.mjs`）的禁用词扫描只看边界区。
        //   缺省（不设 env）只付一次 `probe_fired` 比较（恒真 ⇒ 直接跳过）。
        if (!probe_fired) applyProbe();
#endif
        // [boundary-begin]
        // ★ 每块边界的**全部**内容（设计 §2.2）：guest 路由（合成 EA / shim 桩 / 派发表）+
        //   profile 取时 + dev 控制层闸门。⛔ 不许长出停机观察 / 服务失败 / 钩子判定 / 临时诊断 ——
        //   那些分别在 Present 观察点（`aot_host.cpp` 的 `observePresentStop`）、固定 EA 的 IR 注入
        //   （`aot/host_hook.cpp`）与各自的服务里。判据在 `tools/test/aot-boundary-shape.test.mjs`
        //   的 `boundary-purity`（禁用词 0 命中 + 正白名单仍在）。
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
        // ★ 2026-12-14 · **派发环**（诊断；`AMAYUI_DISPATCH_RING=0` 关，缺省 ON）。`ea` 在这里被确定为
        //   本块入口 ⇒ 记一格 `{ea, src}`：2 次 store + 一次索引自增（`&` 取模，环长是 2 的幂）。
        //   `src` 回答"这个 EA 由谁交回"（`lifted` 块的 next / `shim` 交回的 next / `lift_dyn`
        //   交回的 miss 目标 / `other` = 入口或合成 EA 泵）—— 停点时按最旧→最新打印。
        //   ⛔ 这里不读时钟、不分配、不建 string；⛔ 不是周期输出（只在停机点 dump 一次）。
        if (ring_on) {
            DispatchRingEntry& ring_slot = dispatch_ring_[dispatch_ring_next_];
            ring_slot.ea = ea;
            ring_slot.src = ea_src;
            ring_slot.ebx = cpu_.r[3];   // ebx（X86::r 下标见 core/x86.h：EAX ECX EDX EBX ESP …）
            ring_slot.esp = cpu_.esp();  // esp（const 访问器，返回 r[kEsp]）
            dispatch_ring_next_ = (dispatch_ring_next_ + 1) & (kDispatchRingSize - 1);
            ++dispatch_ring_written_;
        }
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

        // ---- ⓪− 控制层闸门（`--control-root`；判定在循环外的 `devBoundaryBeforePump`）----
        //   ★ 产品档（`kDevControl == false`）这里是一条恒假分支 ⇒ 边界上没有 `Control` 符号引用。
        if constexpr (lift::kDevControl) {
            if (devBoundaryBeforePump(ea)) break;
        }

        // ★ **外部停 / `--time-limit` / 服务失败**不在这里：它们的观察点 = Present 闸门
        //   （`AotHost::presentGateThunk` → `observePresentStop`，`present()` 返回前每帧一次）。
        //   块边界只剩 guest 路由 + profile + dev 控制层（`--until` / `--max-insns`）。
        //   ⛔ 不要把这几条判据加回边界：那会让"停在哪一帧"依赖块切分（见设计 §3.3 / §3.5）。

        // ---- ② 两个合成 EA（必须在"桩 EA ⇒ lift_shim"之前）----
        //   ★ 顺序的真正理由：它们**不在派发表里**（是宿主合成的返回点，不是镜像里的代码），
        //     晚于 ③ 的查表就会落 `DecodeError`（`aot_run.cpp:800-814` 的响亮停）。
        //   ⛔ 旧注释写的「它们都落在桩页范围内」是**假的**：`0x7FFEF008/010/014` 全在桩页
        //     上界 `0x7FFE9000` **之上**（桩页 = `[0x7FFE1000, 0x7FFE9000)`，`image.h` 的 `GuestLayout::shim_page`）；
        //     页内判定（`stub_off < stub_span`）对它们恒假 ⇒ 它们从来不是"桩 EA"。
        //   ★ P5：主线程不再认 `0x7FFEF004`（定时器回调返回点）—— 那条回调由 winmm 服务的
        //     第二上下文跑，`AotWinmmRunner` 自己认返回点；主线程真撞到它只会落"EA 不在派发表"的响亮停。
        //   ★ P（P2 §3.1）：泵的**首判**在循环里内联（≈13 条），只有命中才进 `pumpSyntheticEas`
        //     （原函数一行不改）—— 旧形状每派发付一次 `bl` + 泵的 fast path ≈29 条。
        //     ⛔ 不把 `seh_.busy()` 提到循环顶缓存：泵自己可能改 SEH 状态（`pumpSeh` 的
        //     `setDispatchPending(false)`）⇒ 缓存值会与状态机不同步。
        //   ★ 判据与泵内首判逐字等价：cont EA 命中 ⇒ 泵走 ①；`seh_.busy()` 命中 ⇒ 泵走 ③（`pumpSeh`）；
        //     都不命中 ⇒ 泵只会返回 `NotHandled`（= 这里的 else）。
        const Pump pumped =
            (cpu_.eip == GuestCallStack::kContinuationEa || seh_.busy()) ? pumpSyntheticEas(r)
                                                                        : Pump::NotHandled;
        if (pumped == Pump::Stop) break;
        if (pumped == Pump::Handled) {
            // 泵可能改了 esp / eip / 寄存器（铺帧 / 恢复现场 / SEH 转移）—— 它改的就是 `cpu_`
            // 本身（A′：`%st` 已是别名）⇒ 反向同步不需要了，只要把块 EA 接上。
            ea = cpu_.eip;
            if (ring_on) ea_src = DispatchSrc::Other;  // 合成 EA（续延 / SEH 派发）⇒ 不是 lifted / shim 交回
            continue;
        }

        // ---- ③ `--until` / `--max-insns`（判定在循环外的 `devBoundaryAfterPump`）----
        //   ★ 产品档（`kDevControl == false`）这两个参数根本不存在 ⇒ 这里是一条恒假分支。
        if constexpr (lift::kDevControl) {
            if (devBoundaryAfterPump(ea)) break;
        }

        // ---- ⑤ 音频 feeder / ⑤' winmm 回调的失败面：**不在这里** ----
        //   ★ 两者都只在服务线程里置自己的无锁失败位；观察点 = Present 闸门（每帧一次
        //     `feederFailed()` / `failedFast()` 读），命中后才进冷路径取文本
        //     （`observePresentStop`；`winmm_.failed(&why)` 会抢 `mu_`，⛔ 不在热路径）。
        //   ★ 为什么可以每帧才看：服务自己只**置位**、主线程在观察点收口 —— 分工不变，只是
        //     观察点从"每块"降到"每帧"（设计 §3.6）。收口补判仍在（`winmm_.failedFast() && r.ok()`）。
        //   ⛔ 不要把这两读加回边界：那是每 4096 条一次的 atomic load（有成本），且会与 Present
        //     观察点形成两个停点（优先级说不清）。

        // ---- ⑤'' 插件私有 opcode 的 handler 表安装：**不在这里** ----
        //   ★ POC 私有 opcode 的块边界探针已删（2026-12-09 用户裁决：测试用、无消费者）。
        //   ★ 0x3F2 的安装点由 **IR 生成期**注入在 `0x4BB412`（`0x4BB40D call sub_417800` 把整张
        //     handler 表重填**之后**）的块入口，一条 `call void @lift_plugin_opcode_init(ptr %cpu)`。
        //   ⇒ 派发路径**零**插件调用、零 guest 读（`core/plugin_opcode_ea.h` / `gen/lift_gen_emit.cpp`）。
        //     ⛔ 不要把探针加回这个循环：那样每派发都要跨 TU 调用 + 读一次 guest dword。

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
            // ★ trace 的 env 判定在 run 开头算一次（`lift::liftAotShimTrace`；OFF 档恒 false，
            //   整段 `[aot-shim]` 编译期消失）。
            const bool trace_on = lift::liftAotShimTrace;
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
            //   `lift_shim` 自己每次都要做注册表反查（`idForStub` = 拿锁 + 线性扫 385 项）。
            //   这里已经拿到 def ⇒ 不该再付那笔。（2026-12-10：块缓存删除后反查是唯一来源。）
            const std::uint32_t shim_id1 = def != nullptr ? def->id + 1u : 0u;
            // ★ 窗口 profile 的 `shim` 桶 + `--profile-slow-frames` 的**按帧**分桶：**共用同一对取时**
            //   （⛔ 不要各取一次 —— 两把取时是两笔仪器税，而且会给出两个不同的 shim 墙钟）。
            //   口径与原来逐字相同：`shim` 桶**精确**（每次调用 2 次取时；shim 只占派发 ~1.4%）。
            //   ★ `def_id` 在**下调之前**取：`lift_shim` 里可能 `addRuntime`（`defs_` 扩容）⇒ 调用后
            //     那个指针可能已失效（`shims.h` 的警告），⛔ 不要读 `def->id`。
            const std::uint32_t def_id = def != nullptr ? def->id : 0u;
            // ★ 2026-12-14（guest fault 现场）：名字缓冲指针 / stub EA 在**调用之前**取。
            //   为什么不 dump 时再 `byId()`：那要拿 `recursive_mutex`，fault 上下文里不允许
            //   （见 `aot_host.h` 的 `DispatchSnapshot` 注释）。`defs_` 是 deque ⇒ 缓冲不移动。
            const char* const def_module = def != nullptr ? def->module.c_str() : nullptr;
            const char* const def_name = def != nullptr ? def->name.c_str() : nullptr;
            const std::uint32_t def_stub_ea = def != nullptr ? def->stub_ea : 0u;
            const bool shim_timed =
                lift::kInstrument && (win_.on || frame_prof_.on) && def != nullptr;
            std::uint64_t shim_wall_t0 = 0;
            if constexpr (lift::kInstrument) {
                if (shim_timed) shim_wall_t0 = windowNowNs();
            }
            // ★ M2′ / M4 的 **trampoline 快分支已于 2026-12-10 删除**（用户裁决）：所有桩 EA 一律
            //   `lift_shim_id` → `invokeById` → `invokePrepared`。`timeGetTime` / `PeekMessageA` 的
            //   直呼只发生在**生成期**站点（`@lift_clock_ms_direct` / `@lift_peek_direct`，见
            //   `lift_abi.h` 与 `aot/shim_{clock,peek}_fast.h`），不经过这条分支。
            //   ⛔ **不换**"执行完做什么"：下面的 `logPresentedFrames` / `!cpu_.running` 归类 /
            //      `kLiftHalt` / `ea = next` / `--max-frames` / `continue` 一行不动（design §1.5 的
            //      后置段就是那张表：帧读数、DDraw Flip 闸门、停机归类；P5 之后没有定时器泵）。
            //   ★ 不需要任何"旧表为空"闸门：P5 之后块边界**没有定时器块**，
            //     定时器回调由 winmm 服务的第二线程跑（`AotWinmmRunner`）；`timeGetTime` 自己不泵
            //     定时器（见 `shimTimeGetTime`），所以"本应在 shim 里跑的定时器回调"在本循环里不存在。
            const std::uint32_t next = ::lift_shim_id(shim_id1, ea, &cpu_);
            // ★ 2026-12-14 · 现场的"最后一个 shim"（3 次 store / 次 shim；shim 只占派发 ~1.4%）：
            //   记 `shim_id1`（= `def->id + 1`，就是上面那个入参）与它**交回**的 `next`。
            //   ⛔ 不存 `def` / `ShimDef*`（按 id 重新解析是 `classifyShimStop` 的口径）；另记
            //   `module` / `name` 的**缓冲指针**与 stub EA —— 那是 guest fault 的 SIGSEGV 上下文里
            //   ⛔ 不能再查表（`byId` 拿锁）时的只读名字来源（deque 缓冲不移动，见头文件注释）。
            last_shim_id1_ = shim_id1;
            last_shim_next_ = next;
            last_shim_module_ = def_module;
            last_shim_name_ = def_name;
            last_shim_stub_ea_ = def_stub_ea;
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
            // ★ 每帧 `[frame] n=` 读数（D）：Present 只在 shim 路径上发生；必须在 `!cpu_.running`
            //   **之前**打 —— `--max-frames` 现在是两条 Present shim 自己在 `present()` 之后置停的，
            //   晚一步就会丢掉最后一帧的读数。★ 位置/顺序**不动**，只加 `frame_watch` 门（设计 §2.2）。
            //   OFF 档整段编译期消失（连那一次 bool load 都没有）。
            if constexpr (lift::kInstrument) {
                if (frame_readout_wanted_) logPresentedFrames();
            }
            // `lift_shim_id` 改的就是 `cpu_`（P1b 后没有 `*st`：`%st` 与 `cpu_.r[]`
            // 是同一块内存）⇒ 这里的 `cpu_` 就是刚执行完那次调用的现场。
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
            if (ring_on) ea_src = DispatchSrc::Shim;  // 这个 EA 是 `lift_shim_id` 交回的 next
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
            // ★ 2026-12-14 · **一次性现场**（`AMAYUI_DISPATCH_RING`；产品档无条件生效，⛔ 不挂
            //   `kInstrument`）：这一次 dump 回答"`ea` 是从哪交回来的"（环 / 最近表项 / 最后一个 shim /
            //   关键槽 / guest 栈 / `lift_dyn` 计数）。⛔ 它不改下面任何一行文案与停因；
            //   ⛔ 打完仍然 `break`（不继续执行未知 EA）。
            dumpDispatchContext(&cpu_, ea, "decode-error");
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
        // ★ P1a：`LiftFn` 只有 `(cpu, mem, ea)` —— `%st` 由生成物入口自己从 `%cpu` 派生
        //   （`getelementptr i8, ptr %cpu, i64 0`），不再是调用方传的第二个指针。
        const std::uint32_t next = fn(&cpu_, mem_.host(0), ea);
        if constexpr (lift::kInstrument) {
            if (win_sample) win_.noteLift(win_b, windowNowNs());
        }
        if (next == ::kLiftHalt) {
            // 生成物里的停机出口：`lift_stop` 置停后的 `ret i32 kLiftHalt`（T1c 的口径）。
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
        if (ring_on) {
            // ★ 这个 EA 是 lifted 块的 `next`。`lift_dyn` 的 miss 会**原样**把目标 EA 交回 trampoline
            //   （见 `lift_abi.cpp` 的 `lift_dyn`）⇒ 用一个 relaxed 标记把那一格标成 `lift_dyn`，
            //   否则现场会把"间接跳转交回的目标"误报成"块自己的 next"（正是 `0x419261` 那一类）。
            if (next == lift::liftDynPendingEa.load(std::memory_order_relaxed)) {
                ea_src = DispatchSrc::LiftDyn;
                lift::liftDynPendingEa.store(0, std::memory_order_relaxed);
            } else {
                ea_src = DispatchSrc::Lifted;
            }
        }
        // [boundary-end]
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
    //    quit / 控制层 / 服务失败观察点先退出，而失败发生在 `stop()` 的 join 期间，Present 观察点
    //    （以及块边界 —— 那里已经没有 `failedFast()` 读）就没机会读到它。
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
    // ③ 服务接管后**没有第二张表**（旧的协作式表已删除；`shimTimeSetEvent` 的 `cpu.winmm == nullptr`
    //    分支是响亮停）。这里只保留反向接线断言：服务指针只能指向本宿主。
    if (cpu_.winmm != nullptr) {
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
    // ★ 摘掉 Present 闸门：下一轮 `run()` 可能不带控制层（⛔ 留一条指向旧 Control 的回调）。
    presenter_.setPresentGate(nullptr, nullptr);
    // ★ 同样摘掉派发现场的接缝：⛔ 在全局里留一个指向 `this` 的回调（下一轮可能不装 / 宿主可能析构）。
    lift::liftDispatchDump = nullptr;
    lift::liftDispatchDumpCtx = nullptr;
    lift::liftDispatchFaultDump = nullptr;
    lift::liftDispatchFaultDumpCtx = nullptr;
    return r;
}

// =====================================================================================
// ★ 2026-12-14 · 派发现场的**唯一实现** —— 三个入口，同一组段落打印函数（⛔ 不复制格式）
//
// 触发面：
//   · `run()` 的 `lookup(ea) == nullptr`（`decode-error`）—— 产品档也有；
//   · `lift_abi.cpp` 的 proto 面 miss（`proto-step-miss` / `proto-entry-not-dispatchable`），
//     经由 `lift::liftDispatchDump` 接缝回调进来；
//   · **guest fault 报告末尾**（`core/fault_state.cpp` 的 `aotFaultHook`），经由
//     `lift::liftDispatchFaultDump` 接缝回调进来。★ 这条在 **SIGSEGV 处理器**里执行 ⇒ 只读
//     `DispatchSnapshot`（POD 环拷贝 + 已登记的名字指针）+ `fprintf`；⛔ 不分配 / 不加锁 /
//     ⛔ 不构造 `std::string` / ⛔ 不 `byId()`（那要拿 `recursive_mutex`）。
//     decode-error 与 fault 的 `派发环` / `最后一个 shim` / `lift_dyn` 三段**逐字同源**。
// 输出纪律：**一个 run 只打一份**（`dispatch_dump_done_` latch；`AMAYUI_DISPATCH_RING=0` 时环那一段
// 明说"已关"，其余各段照打）。⛔ 不改停因、⛔ 不改 stdout、⛔ 不改 guest 状态。
// =====================================================================================
const char* AotHost::dispatchSrcName(DispatchSrc src) {
    switch (src) {
        case DispatchSrc::Lifted: return "lifted";
        case DispatchSrc::Shim: return "shim";
        case DispatchSrc::LiftDyn: return "lift_dyn";
        case DispatchSrc::Other: return "other";
    }
    return "?";
}

void AotHost::dispatchDumpThunk(void* ctx, void* cpu, std::uint32_t ea, const char* why) {
    if (ctx == nullptr) return;
    static_cast<AotHost*>(ctx)->dumpDispatchContext(static_cast<X86*>(cpu), ea, why);
}

void AotHost::dispatchFaultDumpThunk(void* ctx, void* cpu, std::uint32_t fault_ea,
                                     bool fault_ea_known) {
    if (ctx == nullptr) return;
    static_cast<AotHost*>(ctx)->dumpDispatchContextOnFault(static_cast<X86*>(cpu), fault_ea,
                                                           fault_ea_known);
}

// ★ 只读快照（口径见 `aot_host.h` 的 `DispatchSnapshot`）：纯 POD 拷贝 + `dispatchStats()` 的
//   本线程拷贝。⛔ 不拿锁、⛔ 不构造 `std::string`、⛔ 分配 —— fault 上下文里也安全。
void AotHost::captureDispatchSnapshot(DispatchSnapshot* out) const {
    out->ring = dispatch_ring_;
    out->ring_next = dispatch_ring_next_;
    out->ring_written = dispatch_ring_written_;
    out->ring_on = dispatch_ring_on_;
    out->shim_id1 = last_shim_id1_;
    out->shim_next = last_shim_next_;
    out->shim_stub_ea = last_shim_stub_ea_;
    out->shim_module = last_shim_module_;
    out->shim_name = last_shim_name_;
    const DispatchStats st = dispatchStats();
    out->lift_dyn_lookups = st.lift_dyn_lookups;
    out->lift_dyn_misses = st.lift_dyn_misses;
    out->table_lookups = st.lookups;
    out->table_hits = st.hits;
    out->table_misses = st.misses;
}

// ---- 2. 派发环（最旧 → 最新）----
//   `ring_written` 是**累计**写入数：< N ⇒ 从 0 起全部有效；≥ N ⇒ 环满了，最旧在 `next`。
void AotHost::writeDispatchRing(std::FILE* out, const DispatchSnapshot& s) {
    const std::size_t ring_have = static_cast<std::size_t>(
        s.ring_written < kDispatchRingSize ? s.ring_written : kDispatchRingSize);
    if (!s.ring_on) {
        std::fprintf(out,
                     "[dispatch] 派发环：**已关**（AMAYUI_DISPATCH_RING=0）⇒ 没有派发来源可看；"
                     "其余各段照打\n");
    } else if (ring_have == 0) {
        // 只有一种可能：这个 EA 是**第一次**派发就被拒的（环还没写过 —— 例如入口 EA 本身就是坏 EA）。
        std::fprintf(out, "[dispatch] 派发环：空（这个 EA 是第一次派发就被拒的）\n");
    } else {
        const std::size_t start = s.ring_written > kDispatchRingSize ? s.ring_next : 0;
        std::fprintf(out, "[dispatch] 派发环（最近 %zu 次，最旧 → 最新；src = 这个 EA 由谁交回）：\n",
                     ring_have);
        for (std::size_t i = 0; i < ring_have; ++i) {
            const DispatchRingEntry& e = s.ring[(start + i) & (kDispatchRingSize - 1)];
            std::fprintf(out, "[dispatch]   ea=%08X src=%s ebx=%08X esp=%08X\n", e.ea,
                         dispatchSrcName(e.src), e.ebx, e.esp);
        }
    }
}

// ---- 4. 最后一个 shim（`module!name` + 它交回的 EA）----
//   `shim_id1` 的来源 = 执行循环里 `def->id + 1`（`lift_shim_id` 的入参）；`shim_next` = 那次
//   调用交回的 next；`shim_module` / `shim_name` 是当时登记的 `const char*`（fault 上下文里
//   ⛔ 不能再查表 —— 那要拿锁）。`id = shim_id1 - 1` 就是 `ShimDef::id`。
void AotHost::writeLastShim(std::FILE* out, const DispatchSnapshot& s) {
    if (s.shim_id1 != 0 && s.shim_module != nullptr && s.shim_name != nullptr) {
        std::fprintf(out, "[dispatch] 最后一个 shim：%s!%s（id=%u）交回 EA=%08X（stub=%08X）\n",
                     s.shim_module, s.shim_name, s.shim_id1 - 1u, s.shim_next, s.shim_stub_ea);
    } else {
        std::fprintf(out, "[dispatch] 最后一个 shim：（本轮没有走过 shim）\n");
    }
}

// ---- 7. `lift_dyn` 计数（S7 的间接跳转面；`DispatchStats` 是**本线程**那份）----
//   `lookups/misses` 是 `lookupUncounted` 的账（不混进 trampoline 的派发账）；
//   表那三个数就是收口摘要 `table :` 行的同一份（misses 已含**这一次** miss）。
void AotHost::writeLiftDynCounts(std::FILE* out, const DispatchSnapshot& s) {
    std::fprintf(out,
                 "[dispatch] lift_dyn：lookups=%llu misses=%llu · table：lookups=%llu hits=%llu "
                 "misses=%llu\n",
                 static_cast<unsigned long long>(s.lift_dyn_lookups),
                 static_cast<unsigned long long>(s.lift_dyn_misses),
                 static_cast<unsigned long long>(s.table_lookups),
                 static_cast<unsigned long long>(s.table_hits),
                 static_cast<unsigned long long>(s.table_misses));
}


void AotHost::dumpDispatchContext(X86* cpu, std::uint32_t ea, const char* stop_name) {
    // ★ 只此一次：`AGENTS.md §12.8-3`（一次性输出不许收 / 周期输出才要 opt-in）。
    //   proto 面先停、trampoline 后看到另一条停时也只留第一份现场（先到的那份更接近坏点）。
    if (dispatch_dump_done_) return;
    dispatch_dump_done_ = true;
    if (cpu == nullptr) cpu = &cpu_;
    const char* name = (stop_name != nullptr && stop_name[0] != '\0') ? stop_name : "?";
    // ★ 先取一份只读快照（与 guest fault 的追加段**同一份**）：下面三段（环 / shim / lift_dyn）
    //   由共用段落函数打印；表项 / engine / 栈仍是 decode-error 专属的深现场。
    DispatchSnapshot snap;
    captureDispatchSnapshot(&snap);

    // ---- 1. 头行（停因 / EA / 表项数 / 指令数 / 帧数）----
    //   `表 N 项` 与 `decode-error` 的 detail 里那个 `表 %zu 项` 同源（`tableSize()`）。
    std::fprintf(stderr,
                 "[dispatch] %s @ EA=%08X · 表 %zu 项 · insns=%llu frames=%llu\n", name, ea,
                 tableSize(), static_cast<unsigned long long>(cpu->insns),
                 static_cast<unsigned long long>(presenter_.frameCount()));

    writeDispatchRing(stderr, snap);

    // ---- 3. 最近的表项（表可枚举：图源是升序 EA 数组 ⇒ 二分；⛔ 不扫 131072 个哈希槽）----
    //   `below` / `above` 是**严格**小于 / 严格大于 `ea` 的最近表项。表键是**块入口** ⇒
    //   `below` 与 `above` 之间夹着 `ea` 就是"块中部 EA"的直接读数（`0x419261` 那种：
    //   below=0x419260 / above=0x419290）。
    std::uint32_t below = 0;
    std::uint32_t above = 0;
    if (!tableNeighbors(ea, &below, &above)) {
        std::fprintf(stderr, "[dispatch] 最近表项：没有生成物（派发表为空）⇒ 无可枚举\n");
    } else {
        char below_buf[16] = "(无)";
        char above_buf[16] = "(无)";
        if (below != 0) std::snprintf(below_buf, sizeof(below_buf), "%08X", below);
        if (above != 0) std::snprintf(above_buf, sizeof(above_buf), "%08X", above);
        std::fprintf(stderr, "[dispatch] 最近表项：小于 EA 的最大项 = %s · 大于 EA 的最小项 = %s\n",
                     below_buf, above_buf);
    }

    // ---- 4. 最后一个 shim（`module!name` + 它交回的 EA）----
    //   ⛔ 不复制格式：与 guest fault 的追加段共用 `writeLastShim`（快照里的名字指针在派发时登记）。
    writeLastShim(stderr, snap);

    // ---- 5. 关键槽（**只打值**；⛔ 不断言"这个槽本来就该是什么"）----
    //   [0x0055E1BC] = engine 单例（`core/engine_marker.h` 的 `kEngineSingletonGlobal`；
    //   唯一的发布点 `0x4BAA3A`，收尾置 0 ⇒ 0 = 未发布 / 已收尾）。
    std::uint32_t engine = 0;
    if (mem_.committed(kEngineSingletonGlobal, 4)) engine = mem_.rd32(kEngineSingletonGlobal);
    std::fprintf(stderr, "[dispatch] [%08X] = %08X（engine 单例；0 = 未发布 / 已收尾）\n",
                 kEngineSingletonGlobal, engine);
    if (engine != 0) {
        // 判据只用**现成的**结构信息（⛔ 不硬写"这就是 Command"）：
        //   · 可执行节 = `PeImage::sectionOfRva` + `PeSectionInfo::executable()`（.text 的代码指针范围）；
        //   · guest 堆 = `GuestLayout::heap_base/size`（engine 是堆上的引擎对象：实测 `T_Command` 就是
        //     `[0x55E1BC]` 的值，见启动 readout 的 `skip-logo : applied @ T_Command=0x…`）。
        //   ★ 任务书的门槛是"**若**落在 .text 的代码指针范围才读 +0xA52F4"；实测 engine 是**堆对象**
        //     （0x0080xxxx），按那一条字面执行这一格就永远读不到 ⇒ 这里把"落点分类"打出来，
        //     读不读只由**它是不是已提交的 guest 地址**决定（读之前 `committed()`，防二次 fault）。
        //     ⛔ 仍然是只读 + 只打值：不声称这个槽"该不该是 0x419260"。
        const PeSectionInfo* sec =
            engine >= image_.image_base ? image_.sectionOfRva(engine - image_.image_base) : nullptr;
        const bool in_code = sec != nullptr && sec->executable();
        const bool in_heap = (engine - layout_.heap_base) < layout_.heap_size;
        std::fprintf(stderr,
                     "[dispatch] engine 落点：%s；%s（.text 判据 = 节表 executable；堆判据 = "
                     "layout.heap_base..+size）\n",
                     in_code ? "可执行节内（代码指针范围）" : "不在可执行节内",
                     in_heap ? "是 guest 堆区间内的对象指针" : "不在 guest 堆区间内");
        const std::uint32_t handler_slot = engine + kOpcodeHandlerSlotOffset;
        if (handler_slot > engine && mem_.committed(handler_slot, 4)) {
            // 依据（`.lst`）：`0x415DF6` 起的 `rep stosd` 装 `0xA509C` 起 0x400 项的表；
            // `0x416470` 写 `[engine+0xA52F4] = offset sub_419260`（脚本 VM opcode 0x96 的 handler）。
            std::fprintf(stderr,
                         "[dispatch] [%08X+0xA52F4] = [%08X] = %08X（opcode 0x96 的 handler 槽；只打值）\n",
                         engine, handler_slot, mem_.rd32(handler_slot));
        } else {
            std::fprintf(stderr,
                         "[dispatch] [%08X+0xA52F4] = [%08X]：**未提交**的 guest 页（或地址回绕）⇒ 读不到\n",
                         engine, handler_slot);
        }
    }

    // ---- 6. guest 栈（esp 起 32 个 word）----
    //   ⛔ 不写第二份格式：直接复用 guest fault 报告的 `dumpGuestStack`（`core/exec.h`）。
    std::fprintf(stderr, "[dispatch] guest 栈现场（与 guest fault 报告同一份实现）：\n");
    dumpGuestStack(*cpu, stderr, 32);

    // ---- 7. `lift_dyn` 计数（与 guest fault 的追加段共用 `writeLiftDynCounts`）----
    writeLiftDynCounts(stderr, snap);
    std::fflush(stderr);
}

// =====================================================================================
// ★ 2026-12-14（`AMAYUI_DISPATCH_RING`）· **guest fault 报告末尾的派发现场**
//
// 上下文：`guestFault` 的 `FaultHook`（`core/fault_state.cpp` 的 `aotFaultHook`）在 SIGSEGV
// 处理器里调用本函数 ⇒ 只许 `fprintf` + 读快照（`memory.h` 的 `FaultHook` 注释）。因此：
//   · 用 `captureDispatchSnapshot`（POD 环拷贝 + 派发时登记的名字指针 + `dispatchStats()` 的本线程拷贝）；
//   · 不枚举派发表邻项 / 不读 engine 槽 / 不重复打 guest 栈（那三样要么要深现场，要么已在上面打过）；
//   · 三段（环 / 最后一个 shim / lift_dyn）与 decode-error 的现场**共用同一组打印函数**。
// 一次性：进程随即 `_Exit(3)`；`dispatch_dump_done_` 与其它入口共用同一个 latch。
// =====================================================================================
void AotHost::dumpDispatchContextOnFault(X86* cpu, std::uint32_t fault_ea,
                                         bool fault_ea_known) {
    if (dispatch_dump_done_) return;
    dispatch_dump_done_ = true;
    if (cpu == nullptr) cpu = &cpu_;
    DispatchSnapshot snap;
    captureDispatchSnapshot(&snap);
    if (fault_ea_known) {
        std::fprintf(stderr,
                     "[dispatch] guest-fault @ EA=%08X · 表 %zu 项 · insns=%llu frames=%llu\n",
                     fault_ea, tableSize(), static_cast<unsigned long long>(cpu->insns),
                     static_cast<unsigned long long>(presenter_.frameCount()));
    } else {
        // safe-mode / 非平台路径：没有 `fault ea` ⇒ ⛔ 不拿 eip 冒充它。
        std::fprintf(stderr,
                     "[dispatch] guest-fault（没有平台 fault EA）@ eip=%08X · 表 %zu 项 · "
                     "insns=%llu frames=%llu\n",
                     cpu->eip, tableSize(), static_cast<unsigned long long>(cpu->insns),
                     static_cast<unsigned long long>(presenter_.frameCount()));
    }
    writeDispatchRing(stderr, snap);
    writeLastShim(stderr, snap);
    writeLiftDynCounts(stderr, snap);
    std::fprintf(stderr,
                 "[dispatch] （寄存器 / guest 栈见上面的 guest fault 报告；本段与 decode-error 的"
                 "现场共用同一组段落实现）\n");
    std::fflush(stderr);
}

}  // namespace aot
}  // namespace lift
