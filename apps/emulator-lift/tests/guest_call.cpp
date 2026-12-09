// emulator-lift · 嵌套 guest 回调栈（P0 / G3；pure）
//
// 判据：shim → guest 回调 → 回到 shim 续延，EAX/ESP 正确。
// ★ 原 ②（"定时器回调插入时 this / 通用寄存器保持"）随非 AOT 定时器路径一起删除
//   （2026-12-03）：插入点只能由 `Machine` 的旧协作式路径构造，产品臂没有这条路径。
//
// ★ 2C-A（2026-12-10）：执行面从解释器 `Machine::run` 改为**直接驱动 `GuestCallStack`**
//   （= AOT 主循环 `pumpContinuation` 做的那两步：认出 `kContinuationEa` → `resume()`）。
//   回调体不再是一段自造机器码：这里把"guest 回调已经 `ret n` 且 EAX = 返回值"的现场
//   直接写进 `X86`，然后调 `resume()`。判据一条没删 —— 帧布局（`[esp]=kContinuationEa`、
//   `[esp+4..]` = 参数）、续延收到的回调结果、`*out` 写回、`ret_ea`/`esp` 收口、ECX 交还
//   仍逐条断言。删掉的只有"解释器真的执行那段回调字节"。
#include <cstdint>
#include <cstdio>
#include <string>

#include "check.h"
#include "core/guest_call.h"
#include "fake_x86.h"

namespace {
constexpr std::uint32_t kCode = 0x00401000u;   // 回调 EA（本文件不执行它）
constexpr std::uint32_t kFakeRet = 0x00402000u;  // 原 shim 的返回地址
constexpr std::uint32_t kCalleeEcx = 0xDEADBEEFu;
}  // namespace

int main() {
    using namespace lift_test;
    lift_fixture::Bare f;
    std::string err;
    g_current_case = "setup";
    LIFT_CHECK(f.ok);
    if (!f.ok) {
        std::fprintf(stderr, "夹具初始化失败：%s\n", f.err.c_str());
        return finish("guest-call");
    }
    // `GuestCallStack` 是 opt-in：接上之后 `cpu.calls` 才非空（与 `Machine::wire()` 同一条）。
    f.initGuestCalls();
    LIFT_CHECK(f.cpu.calls != nullptr);

    lift::X86& cpu = f.cpu;
    // 回调帧铺在主栈已提交区里（`Bare::init()` 提交了整段主栈）。
    const std::uint32_t saved_esp = f.layout.stack_top - 0x40u;
    cpu.esp() = saved_esp;
    f.mem.wr32(saved_esp, kFakeRet);  // 假装是某个 shim 的返回地址
    const std::uint32_t caller_ecx = 0x12345678u;
    cpu.ecx() = caller_ecx;

    g_current_case = "single-callback";
    std::uint32_t cont_calls = 0;
    std::uint32_t cont_esp = 0;
    std::uint32_t cont_ecx = 0;
    lift::GuestContinuation cont = [&](lift::X86& c, std::uint32_t result, std::uint32_t* out) {
        ++cont_calls;
        LIFT_CHECK_EQ_U32(result, 0x11111111u);
        // 续延看到的是**调用方**的 esp / ECX（`resume()` 在进续延前归位）。
        cont_esp = c.esp();
        cont_ecx = c.ecx();
        *out = 0xABCDEF01u;
        return true;
    };
    // cleanup_bytes = 原 shim 返回时要抬的栈字节（stdcall 的 4 + argc*4；两个参数）。
    LIFT_CHECK(f.cpu.calls->start(cpu, kCode, {0x1u, 0x2u}, 4u + 4u * 2u, "test1", cont, &err,
                                  kCalleeEcx));

    // ---- 帧布局（本用例的核心判据：逐字段）----
    const std::uint32_t frame_esp = saved_esp - (4u + 4u * 2u);
    LIFT_CHECK_EQ_U32(cpu.eip, kCode);
    LIFT_CHECK_EQ_U32(cpu.esp(), frame_esp);
    LIFT_CHECK_EQ_U32(cpu.ecx(), kCalleeEcx);           // thiscall 的 this 在交控制权前写好
    LIFT_CHECK_EQ_U32(f.mem.rd32(frame_esp + 0u), lift::GuestCallStack::kContinuationEa);
    LIFT_CHECK_EQ_U32(f.mem.rd32(frame_esp + 4u), 0x1u);  // 参数按源码顺序
    LIFT_CHECK_EQ_U32(f.mem.rd32(frame_esp + 8u), 0x2u);
    LIFT_CHECK(f.cpu.calls->active());
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.cpu.calls->depth()), 1);
    LIFT_CHECK(std::string(f.cpu.calls->currentApi()) == "test1");

    // ---- 模拟 guest 回调 `ret 8` 落到续延桩：EAX = 回调返回值 ----
    cpu.eax() = 0x11111111u;
    cpu.esp() = saved_esp;  // ret 4 + retn 8 ⇒ 回到 saved_esp
    cpu.eip = lift::GuestCallStack::kContinuationEa;
    LIFT_CHECK(f.cpu.calls->resume(cpu, &err));

    g_current_case = "result";
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(cont_calls), 1);
    LIFT_CHECK_EQ_U32(cont_esp, saved_esp);
    LIFT_CHECK_EQ_U32(cont_ecx, caller_ecx);       // 续延看到调用方的 ECX（不是 callee 的）
    LIFT_CHECK_EQ_U32(cpu.eip, kFakeRet);          // 回到原 shim 的调用点
    LIFT_CHECK_EQ_U32(cpu.eax(), 0xABCDEF01u);     // 续延写回的 *out
    LIFT_CHECK_EQ_U32(cpu.esp(), saved_esp + 4u + 4u * 2u);  // 抬 cleanup_bytes
    LIFT_CHECK(!f.cpu.calls->active());
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.cpu.calls->depth()), 0);

    return finish("guest-call");
}
