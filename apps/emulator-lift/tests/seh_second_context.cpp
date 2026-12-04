// emulator-lift · `seh-second-context`（P3 · C-2 的守卫；pure 档）
//
// 判据（红了意味着什么）：
//   ① `sehOf(winmm_cpu_)` 必须指向 **winmm 自己的** `Seh`（`WinmmContext::seh()`），
//      而不是 `host->seh()`（主线程那一台）。
//   ② 回调（worker 宿主线程）里经 `RaiseException` 派发后：`WinmmContext::seh().raiseCount()` 增加，
//      `Machine::seh().raiseCount()` **不变**；`step()` 返回 `CallHandler` 且 handler EA / 计数来自
//      winmm 的链（主 Seh 的 `handlerCalls` / `unhandledCount` 全是 0）。
//   ③ 第二上下文真的在**另一条宿主线程**上（设计 §7.2 的派生断言；否则"第二上下文"可能只是
//      主线程上的一份拷贝）。
//
// ★ P3-6（空链不计数）：`Seh::beginRaise` 在 `fs:[0] == kSehChainEnd` 时**先**返回 false，
//   `++raises_` 在成功路径上（`seh.cpp`）⇒ 必须先在 **winmm TEB** 的 `fs:[0]` 铺一条合法
//   `EXCEPTION_REGISTRATION_RECORD` 链（`record[0]=0xFFFFFFFF` / `record[4]=handler_ea`），
//   否则 `raiseCount()` 恒 0、本用例会误红。照 `tests/seh.cpp` 的 `initTeb` 夹具。
//
// ★ P3-7：`Machine::initBare` 不建主 TEB / TLS 页（只有 `prepare()` 的 `setupProcessStructures`
//   会建）⇒ 夹具照 `tests/audio.cpp` / `tests/seh.cpp` 自己铺一页主 TEB，让
//   `WinmmContext::prepare` 的"整页拷主 TEB"路径真的被走到。
//
// ★ 只经 `WinmmContext::runShimOnly`（测试专用 runner）调真实 `RaiseException` shim；
//   ⛔ 不跑真 guest 指令、不引入 AOT。
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>

#include "check.h"
#include "fixture.h"
#include "interp/machine.h"
#include "runtime/seh.h"
#include "runtime/winmm_context.h"
#include "win32-shim/register.h"

namespace {

// 假链上的 handler EA：只被读、不执行（`step()` 只把它写进 cpu.eip）。
constexpr std::uint32_t kHandlerEa = 0x00401000u;
constexpr std::uint32_t kShimReturnEa = lift_fixture::kSentinel;

// 照 `tests/seh.cpp` / `tests/winmm_context.cpp` 的夹具先例铺主 TEB（P3-7）。
bool setupMainTeb(lift::Machine& m) {
    const lift::GuestLayout& layout = m.layout();
    const std::uint32_t teb = layout.teb_ea;
    if (!m.mem().commitZeroed(teb, 0x1000u, lift::RegionKind::Teb, "fixture-main-teb")) return false;
    m.mem().wr32(teb + 0x00u, 0xFFFFFFFFu);                            // 主线程自己的链头
    m.mem().wr32(teb + 0x04u, layout.stack_top);                       // StackBase
    m.mem().wr32(teb + 0x08u, layout.stack_top - layout.stack_size);   // StackLimit
    m.mem().wr32(teb + 0x18u, teb);                                    // Self
    m.mem().wr32(teb + 0x24u, 0x00001004u);                            // UniqueThread（主线程）
    m.mem().wr32(teb + 0x2Cu, layout.tls_array_ea);                    // ThreadLocalStoragePointer
    m.mem().wr32(teb + 0x30u, layout.peb_ea);                          // ProcessEnvironmentBlock
    m.cpu().fs_base = teb;
    return true;
}

}  // namespace

int main() {
    using namespace lift_test;

    lift_fixture::Fixture f;
    LIFT_CHECK(f.ok);
    if (!f.ok) return finish("seh-second-context");
    lift::Machine& m = f.m;

    // `initBare` 不跑 `prepare` ⇒ 不注册任何 shim（`machine.cpp` 的 register 只在 `prepare` 里）。
    lift::registerKernel32Shims(m.shims());
    lift::registerBootstrapShims(m.shims());

    g_current_case = "seh-second-context/prepare";
    if (!setupMainTeb(m)) {
        LIFT_CHECK(false);
        return finish("seh-second-context");
    }
    const lift::GuestLayout& layout = m.layout();

    // 给本用例要调的 shim 发桩 EA（⛔ 不写字面量；与 `Fixture::use` 同一口径）。
    const std::uint32_t stub_raise = f.use("RaiseException");
    LIFT_CHECK(stub_raise != 0);
    lift::ShimDef* def_raise = m.shims().findMutable("kernel32", "RaiseException");
    LIFT_CHECK(def_raise != nullptr);
    if (def_raise == nullptr) return finish("seh-second-context");

    // 源 = 主 CPU 的一份拷贝（`prepare` 会把它整份拷进第二上下文）。
    lift::X86 source = m.cpu();

    // `WinmmContext::prepare` 要提交三页、读主 TEB ⇒ 调用方线程 / 持令牌（与产品同口径）。
    lift::guestToken().arm();
    lift::WinmmContext ctx;
    {
        const lift::GuestToken::Guard guard(lift::guestToken());
        std::string err;
        const bool ok = ctx.prepare(source, layout, m.mem(), nullptr, nullptr, &err);
        LIFT_CHECK(ok);
        if (!ok) {
            std::fprintf(stderr, "WinmmContext::prepare 失败：%s\n", err.c_str());
            return finish("seh-second-context");
        }
    }
    LIFT_CHECK(ctx.prepared());

    // ---- ① 每上下文一台 `Seh` ----
    LIFT_CHECK(&lift::sehOf(ctx.cpu()) == &ctx.seh());
    LIFT_CHECK(m.cpu().seh == nullptr);  // 主 CPU 没有第二个 Seh（回落 host->seh()）

    // ---- P3-6：在 **winmm TEB** 的 fs:[0] 铺一条合法 record 链（否则 raiseCount 不增）----
    const std::uint32_t record = f.zeroData(8);
    LIFT_CHECK(record != 0);
    m.mem().wr32(record + 0u, lift::kSehChainEnd);  // 链末端
    m.mem().wr32(record + 4u, kHandlerEa);          // handler EA（只读，不执行）
    m.mem().wr32(ctx.teb() + 0u, record);           // winmm TEB 的 ExceptionList

    // 主 `Seh` 的基线（整轮都不许变）。
    const std::uint64_t main_raises_before = m.seh().raiseCount();
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(main_raises_before), 0);

    // ---- ② 回调路径：在 worker 宿主线程上经 shim 调 RaiseException ----
    g_current_case = "seh-second-context/raise";
    struct WorkerOut {
        bool other_thread = false;
        bool ok = false;
        std::uint32_t eip_after_raise = 0;
        std::uint64_t winmm_raises = 0;
        std::uint64_t winmm_handler_calls = 0;
        bool step_call_handler = false;
        std::uint32_t handler_ea = 0;
        std::string err;
    } out;

    const std::thread::id main_id = std::this_thread::get_id();
    const std::uint32_t winmm_thread_id = ctx.threadId();
    LIFT_CHECK_NE_U32(winmm_thread_id, m.cpu().shim.thread_id);

    std::thread worker([&] {
        out.other_thread = std::this_thread::get_id() != main_id;
        std::string err;
        // `RaiseException(code, flags, nargs, args)`：code 用真机 C++ EH 的形状；nargs=0。
        const bool raised =
            ctx.runShimOnly(*def_raise, {0xE06D7363u, 0u, 0u, 0u}, kShimReturnEa, &err);
        if (!raised) {
            out.err = err;
            return;
        }
        out.eip_after_raise = ctx.cpu().eip;
        out.winmm_raises = ctx.seh().raiseCount();
        // 块边界：认领这次派发，铺 handler 帧（`step` 自身不依赖宿主线程）。
        std::string why;
        const lift::SehStep step = ctx.seh().step(ctx.cpu(), m.mem(), &why);
        out.step_call_handler = step.kind == lift::SehStep::Kind::CallHandler;
        out.handler_ea = step.handler_ea;
        out.winmm_handler_calls = ctx.seh().handlerCalls();
        out.ok = true;
    });
    worker.join();

    LIFT_CHECK(out.ok);
    if (!out.ok) std::fprintf(stderr, "worker 失败：%s\n", out.err.c_str());
    LIFT_CHECK(out.other_thread);
    LIFT_CHECK_EQ_U32(out.eip_after_raise, lift::kSehDispatchEa);  // shim 的 take_control

    // ---- winmm 的 Seh 增加，主 Seh 不动 ----
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(out.winmm_raises), 1);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(ctx.seh().raiseCount()), 1);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(m.seh().raiseCount()), 0);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(m.seh().handlerCalls()), 0);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(m.seh().unhandledCount()), 0);

    // ---- handler 来自 winmm TEB 的那条链 ----
    LIFT_CHECK(out.step_call_handler);
    if (!out.step_call_handler) {
        std::fprintf(stderr, "winmm Seh 没有走到 CallHandler（handler_ea=0x%08X）\n", out.handler_ea);
    }
    LIFT_CHECK_EQ_U32(out.handler_ea, kHandlerEa);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(out.winmm_handler_calls), 1);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(ctx.seh().handlerCalls()), 1);
    // `step` 已把 handler 帧铺到 cpu 上（只读断言，不执行）。
    LIFT_CHECK_EQ_U32(ctx.cpu().eip, kHandlerEa);

    // 清掉 levels / pending（⛔ `reset()` 不清计数 —— 计数在上面的断言里已经用过）。
    ctx.seh().reset();
    LIFT_CHECK(!ctx.seh().busy());

    // ---- 令牌不变式 ----
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(lift::guestToken().violations()), 0);
    LIFT_CHECK(lift::guestToken().maxConcurrent() <= 1);

    return finish("seh-second-context");
}
