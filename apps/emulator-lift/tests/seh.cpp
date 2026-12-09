// emulator-lift · SEH / C++ EH 派发的 **pure 守卫**（`RaiseException` / `RtlUnwind`）
//
// 真源：需求单 `REQ-01M708DF24KY0QZNEHY66S0HYW`（取证 + 设计 `.tmp/reveq/<该单>/design.md`、
// 补字节 `.tmp/reveq/01M713MSM6WKDDTMHCXR6FJX5Q/report.md`）· 实现 `src/core/seh.{h,cpp}` ·
// 接线 `Machine::pumpSeh`（解释器）/ `AotHost::pumpSeh`（AOT，产品臂）。
//
// ★ 2C-A（2026-12-10）：执行面从解释器 `Machine::run` 改为**直接驱动 `Seh` 状态机**
//   （= 块边界 `pumpSeh` 做的那几步：`beginRaise` / `beginUnwind` → `step()` → 认领 handler 帧，
//   再以"handler 已 `ret 16` 且 EAX = disposition"的现场推进）。⛔ 不再有 `placeCode` / 自造
//   handler 机器码 / `m.run`，也⛔ 不断 `RunResult` 的停因字符串。
//   这样保留的判据（一条没删）：
//     A 单 record：record 字段逐位透传（code/flags/nargs/Info[0]/ExceptionAddress）·
//       `pRN` 就是链上那条 record · 初始 CONTEXT = 抛出瞬间（Eip=调用下一条、Esp=进入 shim 时的 esp）·
//       `fs:[0]` 在派发期间不变 · disposition=1 且**可继续**时整份装载 CONTEXT
//       （**8 个 GPR 各写一个互不相同的非零值 + Eip/Esp 逐位断言**）。
//     ★ A/B/C/E 都经**真 shim**（`RaiseException` / `RtlUnwind`）发起：`entry_esp` / `ret_ea`
//       由 shim 的 `cpu.esp()` / `call.ret_ea` **派生**（`handoffOf`），不是夹具常量；
//       同时钉住"shim 把控制交给 `kSehDispatchEa`"这一步。
//     B 两层 record 都返 0 ⇒ **必须非 ok 停机**（`Stop`，⛔ 不许静默 no-op）：链序、`unhandledCount`。
//     C `RtlUnwind`：`ExceptionFlags |= 2` · 端点不含外层 · `fs:[0] == TargetFrame` ·
//       TargetIp==0 正常返回（esp 形同被 `ret 16`）；TargetIp!=0 落到目标（同一 esp 口径 + EAX）。
//     D 影子栈：展开落地按 esp 丢"被跳过的帧"（`WindowProfiler` 直接断言；⛔ 不许静默偏大）。
//     E 非连续异常 + disposition=1 ⇒ 响亮停（独立 `noncontinuable_violation`，detail 点名
//       `0xC0000025` / `EXCEPTION_NONCONTINUABLE_EXCEPTION`）· 宿主不写 guest 的登记节点。
//
// ★ 删掉的**只有解释器执行面**（不是判据）：
//   · handler 真的被 guest 执行（A6 的"真的跳到 catch"、C 的落点标记、B/E 的 `after_ea==0`）——
//     那需要执行一段自造机器码；AOT 臂只跑 build 期生成的 IR，纯 CTest 没有任意字节执行器。
//   · `RunResult.reason/detail` 的逐字断言（`UnhandledException` / `NonContinuableException` 的
//     映射在 `Machine::pumpSeh` 里，随解释器一起退役；状态机自己的 `SehStep::Stop` + detail 仍在断言）。
//   ★ A6 的"整份装载 CONTEXT"**保留**：改成 handler 直接改 guest 的 CONTEXT，再看状态机是否把
//     8 个 GPR + Eip/Esp 逐位装回（这正是 `loadContext` 的合同，与"谁执行 handler"无关）。
//
// ⛔ 不要拿这些当守卫："跑一遍 room-exit.graph 没崩"（那是 assets/真机验收）·
//    "handler 的 EA == 0x413551"（游戏数据常量，换导出就废）· 真实 CRT 的 CONTEXT 布局
//    （夹具里的 handler 是我们自己写的，它读的偏移就是我们写的偏移 ⇒ 断言恒真）。
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

#include "check.h"
#include "core/seh.h"
#include "fake_x86.h"
#include "aot/window_profile.h"
#include "win32-shim/register.h"

namespace {

using lift_fixture::Bare;

constexpr std::uint32_t kThrowCode = 0xE06D7363u;  // 取证：_CxxThrowException 的 code
constexpr std::uint32_t kThrowFlags = 0x1u;        // 取证：EXCEPTION_NONCONTINUABLE
// ★ "可继续"的异常（`dwExceptionFlags = 0`）。A 组用它：只有可继续的异常上，
//   "handler 改 CONTEXT + 返回 1 ⇒ 从新 CONTEXT 继续跑"才是**文档允许**的形状
//   （<https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-raiseexception>：
//   `dwExceptionFlags` 的 0 = continuable；`EXCEPTION_NONCONTINUABLE` 上**任何**继续尝试都会
//   改抛 `EXCEPTION_NONCONTINUABLE_EXCEPTION`(0xC0000025)）。E 组守那一形状。
constexpr std::uint32_t kContinuableFlags = 0x0u;
constexpr std::uint32_t kInfo0 = 0x19930520u;      // 取证：Info[0]（EH magic，**不许**被宿主合成）
constexpr std::uint32_t kThrowInfo = 0x00544774u;  // 取证：pThrowInfo（_TI1?AVCommand_Exit_Exception@@）
constexpr std::uint32_t kObjectPtr = 0x0022FF10u;  // 夹具的"异常对象"指针（只断言透传）
// E：guest 的登记节点尾巴（`_JumpToContinuation` 读 `[pRN-4]`、handler 读 `[pRN+8]`）——
// 宿主只许读 `[pRN]` / `[pRN+4]`，这三个字必须原样不动。
constexpr std::uint32_t kGuestSavedEsp = 0x0007FFE00u;
constexpr std::uint32_t kGuestTryState = 0x00000002u;
constexpr std::uint32_t kGuestFrameEbp = 0x0007FFE0Cu;

// 本文件**不执行**这些 EA：它们只作为"handler / catch 体"的地址值进 record / CONTEXT。
constexpr std::uint32_t kHandlerInner = 0x00401000u;
constexpr std::uint32_t kHandlerOuter = 0x00401010u;
constexpr std::uint32_t kCatchEa = 0x00403000u;  // CONTINUE_EXECUTION 的落点

// `Seh::step` 的驱动：认领 handler 帧 → 模拟 handler `ret 16` + EAX(disposition) → 再走一步。
// 这一步等价于块边界 `pumpSeh` 的"handler 已返回"分支，⛔ 不执行任何 guest 指令。
struct Driver {
    explicit Driver(Bare& b) : f(b) {}
    Bare& f;
    std::string why;
    std::uint32_t last_frame = 0;
    std::uint32_t last_pRN = 0;   // 链上的 EXCEPTION_REGISTRATION_RECORD（handler 第 2 个参数）
    std::uint32_t calls = 0;

    lift::SehStep step() { return f.seh().step(f.cpu, f.mem, &why); }

    bool takeHandler(lift::SehStep s) {
        if (s.kind != lift::SehStep::Kind::CallHandler) return false;
        last_frame = s.frame_esp;
        last_pRN = f.mem.rd32(s.frame_esp + 8u);
        ++calls;
        return true;
    }
    // handler 看得到的 EXCEPTION_RECORD / CONTEXT / DISPATCHER_CONTEXT（合成帧的 3 个参数）。
    std::uint32_t recEa() const { return f.mem.rd32(last_frame + 4u); }
    std::uint32_t ctxEa() const { return f.mem.rd32(last_frame + 0x0Cu); }
    std::uint32_t dcEa() const { return f.mem.rd32(last_frame + 0x10u); }

    lift::SehStep returnHandler(std::uint32_t disposition) {
        // handler 的 `ret 16`：返回地址 + 4 个参数 ⇒ esp 抬 20。
        f.cpu.esp() = last_frame + 4u + 16u;
        f.cpu.eip = lift::kSehHandlerReturnEa;
        f.cpu.eax() = disposition;
        return step();
    }
};

// 铺一条 record 链：`head` 是链头，`tail_next` 是链末端。
std::uint32_t makeRecord(Bare& f, std::uint32_t next, std::uint32_t handler) {
    const std::uint32_t rec = f.zero(12);
    f.mem.wr32(rec + 0u, next);
    f.mem.wr32(rec + 4u, handler);
    f.mem.wr32(rec + 8u, 0u);
    return rec;
}

// 夹具装配：主 TEB + 真 shim 注册（`RaiseException` / `RtlUnwind` 在 `registerBootstrapShims`）。
bool prepare(Bare& f) {
    if (!f.ok) return false;
    if (!f.initMainTeb()) return false;
    lift::registerBootstrapShims(f.shims);
    return true;
}

// 真 shim → 状态机的一次交接。`entry_esp` / `ret_ea` **不是夹具常量**：
//   · `entry_esp` = 进入 shim 时的 esp（shim 里 `cpu.esp() += 4 + stdcall_bytes` ⇒ 从收口后的 esp 反推）；
//   · `ret_ea`   = 调用点的返回地址（= `ShimCall::ret_ea`，就是 `[entry_esp]` 那个字）。
struct Handoff {
    std::uint32_t entry_esp = 0;
    std::uint32_t ret_ea = 0;
};
Handoff handoffOf(Bare& f) {
    Handoff h;
    h.entry_esp = f.cpu.esp() - (4u + 4u * 4u);  // 两条 shim 都是 stdcall 4 参
    h.ret_ea = f.mem.rd32(h.entry_esp);
    return h;
}
Handoff raiseViaShim(Bare& f, std::uint32_t flags, std::uint32_t nargs, std::uint32_t args_ea) {
    f.invoke("kernel32", "RaiseException", {kThrowCode, flags, nargs, args_ea});
    return handoffOf(f);
}
Handoff unwindViaShim(Bare& f, std::uint32_t target_frame, std::uint32_t target_ip,
                      std::uint32_t exc_rec, std::uint32_t return_value) {
    f.invoke("kernel32", "RtlUnwind", {target_frame, target_ip, exc_rec, return_value});
    return handoffOf(f);
}

// =====================================================================================
// A：单 record + handler（record 透传 / 初始 CONTEXT / disposition=1 整份装载）
// =====================================================================================
void caseA() {
    lift_test::g_current_case = "seh/A-single-record";
    Bare f;
    LIFT_CHECK(prepare(f));
    if (!f.ok) return;

    const std::uint32_t info[3] = {kInfo0, kObjectPtr, kThrowInfo};
    const std::uint32_t info_ea = f.data(info, sizeof(info));
    const std::uint32_t rec_ea = makeRecord(f, lift::kSehChainEnd, kHandlerInner);
    f.mem.wr32(f.setup().teb, rec_ea);  // `fs:[0]` 链头

    const std::uint32_t new_esp = f.layout.stack_top - 0x800u;
    f.mem.wr32(new_esp, 0xFFFFFFFFu);  // CONTEXT 落点的哨兵（不执行，只保持现场自洽）

    // ★ 经**真 shim** 发起：`entry_esp` / `ret_ea` 由 shim 的 `cpu.esp()` / `call.ret_ea` 派生。
    const Handoff ho = raiseViaShim(f, kContinuableFlags, 3u, info_ea);
    LIFT_CHECK_EQ_U32(f.cpu.eip, lift::kSehDispatchEa);  // shim 把控制交给状态机
    LIFT_CHECK_EQ_U32(ho.ret_ea, lift_fixture::kSentinel);  // invoke 铺的返回地址

    Driver d{f};
    lift::SehStep s = d.step();
    LIFT_CHECK(d.takeHandler(s));
    if (s.kind != lift::SehStep::Kind::CallHandler) return;

    // ---- A1/A2：handler 被调 1 次，pRN 就是链上那条 record ----
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.seh().handlerCalls()), 1);
    LIFT_CHECK_EQ_U32(d.last_pRN, rec_ea);
    LIFT_CHECK_EQ_U32(s.handler_ea, kHandlerInner);
    LIFT_CHECK_EQ_U32(f.mem.rd32(f.setup().teb), rec_ea);  // A7：派发期间链头不变

    // ---- A3/A4：EXCEPTION_RECORD 逐位透传（⛔ 不许合成 0x1994000）----
    const std::uint32_t rec = d.recEa();
    LIFT_CHECK_EQ_U32(f.mem.rd32(rec + 0x00u), kThrowCode);
    LIFT_CHECK_EQ_U32(f.mem.rd32(rec + 0x04u), kContinuableFlags);
    LIFT_CHECK_EQ_U32(f.mem.rd32(rec + 0x08u), 0u);          // ExceptionRecord
    LIFT_CHECK_EQ_U32(f.mem.rd32(rec + 0x0Cu), ho.ret_ea);   // ExceptionAddress = call.ret_ea
    LIFT_CHECK_EQ_U32(f.mem.rd32(rec + 0x10u), 3u);          // NumberParameters
    LIFT_CHECK_EQ_U32(f.mem.rd32(rec + 0x14u), kInfo0);      // ExceptionInformation[0]

    // ---- A5：初始 CONTEXT = **抛出瞬间**（Esp = 进入 shim 时的 esp，Eip = call 的下一条）----
    const std::uint32_t ctx = d.ctxEa();
    LIFT_CHECK(ctx != 0);
    LIFT_CHECK_EQ_U32(f.mem.rd32(ctx + 0x00u), 0x00010007u);  // CONTEXT_FULL
    LIFT_CHECK_EQ_U32(f.mem.rd32(ctx + 0xB8u), ho.ret_ea);    // Eip
    LIFT_CHECK_EQ_U32(f.mem.rd32(ctx + 0xC4u), ho.entry_esp); // Esp
    LIFT_CHECK(d.dcEa() != 0);

    // ---- A6：disposition=1 且**可继续** ⇒ 整份装载 CONTEXT（8 GPR + Eip/Esp）----
    // ★ 8 个 GPR 各写一个**互不相同**的非零值：漏装任何一个都会红（原版只写 3 个，
    //   Ecx/Edx/Esi/Edi 的槽与 CPU 原值同为 0 ⇒ 漏装不会红）。
    f.mem.wr32(ctx + 0x9Cu, 0x11112222u);  // Edi
    f.mem.wr32(ctx + 0xA0u, 0x33334444u);  // Esi
    f.mem.wr32(ctx + 0xA4u, 0x55556666u);  // Ebx
    f.mem.wr32(ctx + 0xA8u, 0x77778888u);  // Edx
    f.mem.wr32(ctx + 0xACu, 0x9999AAAAu);  // Ecx
    f.mem.wr32(ctx + 0xB0u, 0x0000CAFEu);  // Eax
    f.mem.wr32(ctx + 0xB4u, new_esp + 4u);  // Ebp
    f.mem.wr32(ctx + 0xB8u, kCatchEa);      // Eip
    f.mem.wr32(ctx + 0xC4u, new_esp);       // Esp
    s = d.returnHandler(1);
    LIFT_CHECK(s.kind == lift::SehStep::Kind::Transfer);
    LIFT_CHECK_EQ_U32(s.eip, kCatchEa);
    LIFT_CHECK_EQ_U32(s.esp, new_esp);
    LIFT_CHECK_EQ_U32(f.cpu.eip, kCatchEa);
    LIFT_CHECK_EQ_U32(f.cpu.esp(), new_esp);
    LIFT_CHECK_EQ_U32(f.cpu.ebp(), new_esp + 4u);
    LIFT_CHECK_EQ_U32(f.cpu.eax(), 0x0000CAFEu);
    LIFT_CHECK_EQ_U32(f.cpu.ebx(), 0x55556666u);
    LIFT_CHECK_EQ_U32(f.cpu.ecx(), 0x9999AAAAu);
    LIFT_CHECK_EQ_U32(f.cpu.edx(), 0x77778888u);
    LIFT_CHECK_EQ_U32(f.cpu.esi(), 0x33334444u);
    LIFT_CHECK_EQ_U32(f.cpu.edi(), 0x11112222u);
    // A8：同帧 catch 不依赖 RtlUnwind。
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.seh().unwindCount()), 0);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.seh().raiseCount()), 1);
    LIFT_CHECK(!f.seh().busy());
}

// =====================================================================================
// B：两层 record 都返 0 ⇒ 必须**响亮停**（"不许变静默 no-op"的机器判据）
// =====================================================================================
void caseB() {
    lift_test::g_current_case = "seh/B-unhandled-is-loud";
    Bare f;
    LIFT_CHECK(prepare(f));
    if (!f.ok) return;

    const std::uint32_t info[3] = {kInfo0, kObjectPtr, kThrowInfo};
    const std::uint32_t info_ea = f.data(info, sizeof(info));
    const std::uint32_t rec_outer = makeRecord(f, lift::kSehChainEnd, kHandlerOuter);
    const std::uint32_t rec_inner = makeRecord(f, rec_outer, kHandlerInner);
    f.mem.wr32(f.setup().teb, rec_inner);

    raiseViaShim(f, kThrowFlags, 3u, info_ea);
    LIFT_CHECK_EQ_U32(f.cpu.eip, lift::kSehDispatchEa);
    Driver d{f};
    lift::SehStep s = d.step();
    LIFT_CHECK(d.takeHandler(s));
    if (s.kind != lift::SehStep::Kind::CallHandler) return;
    LIFT_CHECK_EQ_U32(d.last_pRN, rec_inner);  // 链序：内层先
    s = d.returnHandler(0);                    // ExceptionContinueSearch
    LIFT_CHECK(d.takeHandler(s));
    if (s.kind != lift::SehStep::Kind::CallHandler) return;
    LIFT_CHECK_EQ_U32(d.last_pRN, rec_outer);  // 外层后
    s = d.returnHandler(0);

    // ★ 核心判据：走到底 ⇒ 状态机 **Stop**（⛔ 不许静默 no-op / 不许被当成"跑完了"）。
    LIFT_CHECK(s.kind == lift::SehStep::Kind::Stop);
    LIFT_CHECK(!d.why.empty());
    LIFT_CHECK(std::strstr(d.why.c_str(), "未处理") != nullptr ||
               std::strstr(d.why.c_str(), "链") != nullptr);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(d.calls), 2);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.seh().handlerCalls()), 2);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.seh().unhandledCount()), 1);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.seh().raiseCount()), 1);
    LIFT_CHECK_EQ_U32(f.mem.rd32(f.setup().teb), rec_inner);  // 正常派发不改链头
    LIFT_CHECK(!f.seh().busy());
}

// =====================================================================================
// C：RtlUnwind（flags | 端点 | 两种落点 | esp 口径）
// =====================================================================================
void caseC() {
    lift_test::g_current_case = "seh/C-rtlunwind";
    Bare f;
    LIFT_CHECK(prepare(f));
    if (!f.ok) return;

    const std::uint32_t rec_outer = makeRecord(f, lift::kSehChainEnd, kHandlerOuter);
    const std::uint32_t rec_inner = makeRecord(f, rec_outer, kHandlerInner);

    // ---- C.1 TargetIp = 0（正常返回）：`fs:[0] == TargetFrame` + esp 口径 ----
    {
        f.mem.wr32(f.setup().teb, rec_inner);
        const Handoff ho = unwindViaShim(f, rec_outer, 0u, 0u, 0u);
        LIFT_CHECK_EQ_U32(f.cpu.eip, lift::kSehDispatchEa);
        LIFT_CHECK_EQ_U32(ho.ret_ea, lift_fixture::kSentinel);  // invoke 铺的返回地址
        const std::uint32_t entry_esp = ho.entry_esp;
        Driver d{f};
        lift::SehStep s = d.step();
        LIFT_CHECK(d.takeHandler(s));
        if (s.kind != lift::SehStep::Kind::CallHandler) return;
        LIFT_CHECK_EQ_U32(s.handler_ea, kHandlerInner);  // 端点不含外层
        LIFT_CHECK_EQ_U32(d.last_pRN, rec_inner);
        // ExceptionFlags |= EXCEPTION_UNWINDING(2)：guest handler 靠它区分相位。
        LIFT_CHECK((f.mem.rd32(d.recEa() + 0x04u) & 0x2u) != 0);
        s = d.returnHandler(0);
        LIFT_CHECK(s.kind == lift::SehStep::Kind::Transfer);
        LIFT_CHECK_EQ_U32(s.eip, ho.ret_ea);             // TargetIp=0 ⇒ 回到 call.ret_ea
        LIFT_CHECK_EQ_U32(s.esp, entry_esp + 4u + 16u);  // 形同被 `ret 16` 返回
        LIFT_CHECK_EQ_U32(f.cpu.eip, ho.ret_ea);
        LIFT_CHECK_EQ_U32(f.cpu.esp(), entry_esp + 4u + 16u);
        LIFT_CHECK_EQ_U32(f.mem.rd32(f.setup().teb), rec_outer);  // 链头落到 TargetFrame
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(d.calls), 1);  // 外层 handler 没被调
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.seh().unwindCount()), 1);
        LIFT_CHECK(!f.seh().busy());
    }

    // ---- C.2 TargetIp != 0：走到目标、同一 esp 口径、EAX = ReturnValue ----
    {
        constexpr std::uint32_t kReturnValue = 0x0000D00Du;
        f.seh().reset();
        f.mem.wr32(f.setup().teb, rec_inner);
        const Handoff ho = unwindViaShim(f, rec_outer, kCatchEa, 0u, kReturnValue);
        LIFT_CHECK_EQ_U32(f.cpu.eip, lift::kSehDispatchEa);
        Driver d{f};
        lift::SehStep s = d.step();
        LIFT_CHECK(d.takeHandler(s));
        if (s.kind != lift::SehStep::Kind::CallHandler) return;
        LIFT_CHECK_EQ_U32(s.handler_ea, kHandlerInner);
        s = d.returnHandler(0);
        LIFT_CHECK(s.kind == lift::SehStep::Kind::Transfer);
        LIFT_CHECK_EQ_U32(s.eip, kCatchEa);                          // 真的落在 TargetIp
        LIFT_CHECK_EQ_U32(s.esp, ho.entry_esp + 4u + 16u);           // 同一 esp 口径
        LIFT_CHECK_EQ_U32(f.cpu.eip, kCatchEa);
        LIFT_CHECK_EQ_U32(f.cpu.esp(), ho.entry_esp + 4u + 16u);
        LIFT_CHECK_EQ_U32(f.cpu.eax(), kReturnValue);
        LIFT_CHECK_EQ_U32(f.mem.rd32(f.setup().teb), rec_outer);
        LIFT_CHECK(!f.seh().busy());  // 状态机已清空
    }
}

// =====================================================================================
// D：影子栈同步（展开 = 不经 ret 的跳转 ⇒ 按落地 esp 丢"被跳过的帧"）
// =====================================================================================
void caseD() {
    lift_test::g_current_case = "seh/D-shadow-stack-drop";
    lift::WindowProfiler p;
    p.setArmed(true);
    p.begin("seh-shadow", 0, 0, 0);
    // 调用链：0x100（esp=0x7000）→ 0x200（0x6FF0）→ 0x300（0x6FE0）；栈向下长 ⇒ 越内层 esp 越小
    p.pushCall(0x100u, 0x1010u, 0x7000u);
    p.pushCall(0x200u, 0x2010u, 0x6FF0u);
    p.pushCall(0x300u, 0x3010u, 0x6FE0u);
    LIFT_CHECK_EQ_I64(p.depth(), 3);
    // 落到目标帧 0x200（esp=0x6FF0）⇒ 只丢更内层的 0x300
    LIFT_CHECK_EQ_I64(p.dropFramesBelowEsp(0x6FF0u), 1);
    LIFT_CHECK_EQ_I64(p.depth(), 2);
    // 已经是目标帧自己的 esp ⇒ 一帧都不丢（⛔ 不许把目标帧也丢掉）
    LIFT_CHECK_EQ_I64(p.dropFramesBelowEsp(0x6FE0u), 0);
    LIFT_CHECK_EQ_I64(p.depth(), 2);
    // 落到更外层（esp=0x8000）⇒ 剩下两帧都被跳过
    LIFT_CHECK_EQ_I64(p.dropFramesBelowEsp(0x8000u), 2);
    LIFT_CHECK_EQ_I64(p.depth(), 0);
    LIFT_CHECK_EQ_I64(p.dropFramesBelowEsp(0x9000u), 0);  // 空栈不是错误
    p.end(0, 0, 0);
}

// =====================================================================================
// E：**非连续异常 + disposition=1 ⇒ 响亮停**（⛔ 不许装载 CONTEXT = 静默丢弃异常）
//
// 形状（`REQ-01M72GAA7CVKBPP9QRT0PRPBTM` 的现场，合成版更可控）：
//   record code=0xE06D7363（= `_CxxThrowException`）· `ExceptionFlags=0x1`（NONCONTINUABLE）·
//   handler 被调、**一个字都不改 CONTEXT**、返回 `disposition=1`（ExceptionContinueExecution）。
// 真机在这里**改抛** `EXCEPTION_NONCONTINUABLE_EXCEPTION`(0xC0000025)（本机 x86-32 原生探针实测：
//   flags=0x1 ⇒ 第二次进 filter 的 code 就是 0xC0000025；且 handler 改了 CONTEXT 也照样改抛）。
// 本线不建模那次第二次派发 ⇒ 停成独立停因（`noncontinuable_violation`），detail 必须点名 0xC0000025。
// ★ 修前（照字面装载 CONTEXT）本用例红：装载后落到 raise 的下一条 ⇒ 异常被静默丢弃。
// =====================================================================================
void caseE() {
    lift_test::g_current_case = "seh/E-noncontinuable-continue-is-loud";
    Bare f;
    LIFT_CHECK(prepare(f));
    if (!f.ok) return;

    const std::uint32_t info[3] = {kInfo0, kObjectPtr, kThrowInfo};
    const std::uint32_t info_ea = f.data(info, sizeof(info));

    // 登记节点的**整块**：`[pRN-4]` / `[pRN]` / `[pRN+4]` / `[pRN+8]` / `[pRN+0xC]` 都是 guest 的。
    // 宿主只许读 `[pRN]`（Next）与 `[pRN+4]`（Handler）—— 其余三个字跑完必须逐字不变。
    const std::uint32_t block = f.zero(32);
    f.mem.wr32(block + 0x0u, 0xAAAAAAAAu);           // 填充（若被写就有痕迹）
    const std::uint32_t rec_ea = block + 8u;         // 让 [pRN-4] 也落在块内
    f.mem.wr32(rec_ea - 4u, kGuestSavedEsp);         // `_JumpToContinuation` 读它当 esp
    f.mem.wr32(rec_ea + 0u, lift::kSehChainEnd);
    f.mem.wr32(rec_ea + 4u, kHandlerInner);
    f.mem.wr32(rec_ea + 8u, kGuestTryState);         // handler 读它当 try 状态字
    f.mem.wr32(rec_ea + 0xCu, kGuestFrameEbp);       // `_JumpToContinuation` 写 ebp = pRN+0xC
    f.mem.wr32(f.setup().teb, rec_ea);

    const Handoff ho = raiseViaShim(f, kThrowFlags, 3u, info_ea);
    LIFT_CHECK_EQ_U32(f.cpu.eip, lift::kSehDispatchEa);
    Driver d{f};
    lift::SehStep s = d.step();
    LIFT_CHECK(d.takeHandler(s));
    if (s.kind != lift::SehStep::Kind::CallHandler) return;

    // ---- ③ handler 真的被派发了（判据不是"根本没派发"），拿到的是 NONCONTINUABLE 的 record ----
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.seh().handlerCalls()), 1);
    LIFT_CHECK_EQ_U32(d.last_pRN, rec_ea);
    const std::uint32_t rec = d.recEa();
    LIFT_CHECK_EQ_U32(f.mem.rd32(rec + 0x00u), kThrowCode);
    LIFT_CHECK_EQ_U32(f.mem.rd32(rec + 0x04u), kThrowFlags);
    LIFT_CHECK_EQ_U32(f.mem.rd32(rec + 0x0Cu), ho.ret_ea);  // ExceptionAddress = call.ret_ea
    const std::uint32_t ctx = d.ctxEa();
    LIFT_CHECK_EQ_U32(f.mem.rd32(ctx + 0xB8u), ho.ret_ea);  // 初始 CONTEXT = 抛出瞬间

    // ---- ① handler 返 1 且**没改 CONTEXT** ⇒ 不许装载 CONTEXT：独立停因 + 点名 0xC0000025 ----
    s = d.returnHandler(1);
    LIFT_CHECK(s.kind == lift::SehStep::Kind::Stop);
    LIFT_CHECK(s.noncontinuable_violation);
    LIFT_CHECK(std::strstr(d.why.c_str(), "0xC0000025") != nullptr);
    LIFT_CHECK(std::strstr(d.why.c_str(), "NONCONTINUABLE") != nullptr);
    // ---- ② 状态机被清空（⛔ 没有"继续执行"这条路）----
    LIFT_CHECK(!f.seh().busy());
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.seh().unhandledCount()), 1);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.seh().raiseCount()), 1);
    // ---- ④ 宿主不写 guest 的登记节点（[pRN-4] / [pRN+8] / [pRN+0xC] 逐字不变）----
    LIFT_CHECK_EQ_U32(f.mem.rd32(rec_ea - 4u), kGuestSavedEsp);
    LIFT_CHECK_EQ_U32(f.mem.rd32(rec_ea + 8u), kGuestTryState);
    LIFT_CHECK_EQ_U32(f.mem.rd32(rec_ea + 0xCu), kGuestFrameEbp);
    LIFT_CHECK_EQ_U32(f.mem.rd32(block + 0x0u), 0xAAAAAAAAu);
}

}  // namespace

int main() {
    caseA();
    caseB();
    caseC();
    caseD();
    caseE();
    return lift_test::finish("seh");
}
