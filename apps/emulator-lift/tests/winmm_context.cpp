// emulator-lift · `winmm-second-context`（P3 · C-1 的守卫；pure 档）
//
// 判据（红了意味着什么）：
//   ① **宿主线程身份**：worker 的 `std::this_thread::get_id()` != 主线程 id
//      （否则"第二上下文"只是主线程上的一份拷贝 ⇒ 假绿；设计 §7.2 的派生断言）。
//   ② **第二上下文真的换了每线程面**：`fs_base == winmm TEB`、`esp ∈ [top-size, top)`、
//      `GetCurrentThreadId() == winmm 的 id != 主 id`、`GetCurrentThread() == 0xFFFFFFFE`（伪句柄）。
//   ③ **入口初值**（§1.5）：`beginFrame` 后 8 GPR=0 / `eflags=0x202` / `fpu` reset / `xmm=0` /
//      `mxcsr=0x1F80` / `esp==top-24` / 5 个参数 + 返回地址逐字；`endFrame` 的"esp 不齐"响亮失败。
//   ④ **TLS 是每线程的**：winmm 上 `TlsSetValue(1, 0xDEADBEEF)` 落进 `winmm_tls_array+4`；
//      主线程的数组槽仍是 0（主 `TlsGetValue(1)` 读到 0）。位图不搬（进程级）。
//   ⑤ **共享内存是正向证据**（P1-8）：winmm 上 `QueryPerformanceCounter` 写 boot 内存 ⇒ 主线程看得到
//      （⛔ 不断言具体时钟值，只断言"不再是哨兵"）。
//   ⑥ `guestToken().violations() == 0` / `maxConcurrent() <= 1`。
//   ⑦ P3-6：空 SEH 链上 `Seh::raiseCount()` 不增（本阶段只断言 `sehOf(cpu)` 指向 winmm 自己的
//      `Seh` 地址；C-2 的 `seh-second-context` 再铺假链验计数）。
//
// ★ P3-7：旧夹具（`Machine::initBare`）不建主 TEB / TLS 页 ⇒ 本夹具走 `BareFixture::initMainTeb()`
//   （`setupProcessStructures` + `cpu.fs_base`，与 `Machine::prepare()` 同一条生产路径）；
//   这样 `WinmmContext::prepare` 的"整页拷主 TEB → 改每线程字段"那条路径（包括
//   `+0x20 UniqueProcess` / `+0x30 PEB` 保留）被**真的**走到。
//
// ★ `ShimOnlyRunner` 是测试侧的一层薄壳：它只把 `WinmmContext::runShimOnly` 暴露成 runner 形状
//   （P4 的产品 runner 走 `lift_shim_id`，不经过这条路径）。它**不跑真 guest 指令**。
//
// ★ 执行面（P0b 2B-B）：`BareFixture`（`initMainTeb()` + `initCriticalSections()`）；⛔ 不实例化
//   `Machine`、⛔ 不跑 guest 字节。
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <string>
#include <thread>

#include "check.h"
#include "fake_x86.h"
#include "core/host_depth.h"
#include "win32-obj/winmm_context.h"
#include "win32-obj/winmm_timers.h"
#include "win32-shim/register.h"

namespace {

// winmm 上下文里"某个 shim 桩"的返回哨兵（不是可执行 EA：ShimOnlyRunner 不跑真 guest）。
constexpr std::uint32_t kShimReturnEa = lift_fixture::kSentinel;

// ★ 测试侧的 `ShimOnlyRunner` 形状（P3 的 §7.2）：真 `X86` + 真 `GuestMemory` + 真 `ShimRegistry`，
//   `run` 不跑真 guest —— 只把 `eip` 设成 shim 桩 EA 并调公开的注册表入口。
struct ShimOnlyRunner {
    lift::WinmmContext& ctx;

    bool run(lift::ShimDef& def, std::initializer_list<std::uint32_t> args, std::uint32_t return_ea,
             std::string* err) {
        return ctx.runShimOnly(def, args, return_ea, err);
    }
    // 按 id 走 `ShimRegistry::invokeById`（与 `run` 是注册表的两个公开执行面）。
    bool runById(std::uint32_t id, std::initializer_list<std::uint32_t> args, std::uint32_t return_ea,
                 std::string* err) {
        return ctx.runShimOnlyById(id, args, return_ea, err);
    }
};

}  // namespace

int main() {
    using namespace lift_test;

    lift_fixture::Bare f;
    LIFT_CHECK(f.ok);
    if (!f.ok) return finish("winmm-second-context");

    // 夹具同样不跑 `prepare` ⇒ 不注册任何 shim（`machine.cpp` 的 register 只在 `prepare` 里）。
    lift::registerKernel32Shims(f.shims);
    lift::registerBootstrapShims(f.shims);

    g_current_case = "winmm-second-context/prepare";
    if (!f.initMainTeb()) {
        LIFT_CHECK(false);
        return finish("winmm-second-context");
    }
    f.initCriticalSections();  // 旧 `Machine::wire()` 恒接的表：保持同一组可见状态
    const lift::GuestLayout& layout = f.layout;
    const std::uint32_t winmm_bottom = layout.winmm_stack_top - layout.winmm_stack_size;

    // ---- 给本用例要调的 shim 发桩 EA（⛔ 不写字面量；与 `BareFixture::use` 同一口径）----
    std::uint32_t stub_tid = f.use("GetCurrentThreadId");
    std::uint32_t stub_thread = f.use("GetCurrentThread");
    std::uint32_t stub_tls_set = f.use("TlsSetValue");
    std::uint32_t stub_tls_get = f.use("TlsGetValue");
    std::uint32_t stub_qpc = f.use("QueryPerformanceCounter");
    LIFT_CHECK(stub_tid != 0 && stub_thread != 0 && stub_tls_set != 0 && stub_tls_get != 0 &&
               stub_qpc != 0);
    lift::ShimDef* def_tid = f.shims.findMutable("kernel32", "GetCurrentThreadId");
    lift::ShimDef* def_thread = f.shims.findMutable("kernel32", "GetCurrentThread");
    lift::ShimDef* def_tls_set = f.shims.findMutable("kernel32", "TlsSetValue");
    lift::ShimDef* def_tls_get = f.shims.findMutable("kernel32", "TlsGetValue");
    lift::ShimDef* def_qpc = f.shims.findMutable("kernel32", "QueryPerformanceCounter");
    LIFT_CHECK(def_tid != nullptr && def_thread != nullptr && def_tls_set != nullptr &&
               def_tls_get != nullptr && def_qpc != nullptr);
    if (def_tid == nullptr || def_thread == nullptr || def_tls_set == nullptr ||
        def_tls_get == nullptr || def_qpc == nullptr) {
        return finish("winmm-second-context");
    }

    // ---- 源：主 CPU 的一份拷贝，并故意把"会被 prepare 清掉的私有面"写脏 ----
    //   ★ 用拷贝而不是 `f.cpu`：既覆盖 `winmm_cpu_ = source` 的拷贝路径，也让主 CPU 保持干净
    //     （主线程后面还要用它验 TLS 槽）。
    lift::X86 source = f.cpu;
    for (std::uint32_t& reg : source.r) reg = 0x11111111u;
    source.eflags = 0;
    source.eip = 0xDEADBEEFu;
    source.gs_base = 0x22222222u;
    source.fpu.top = 3;
    source.fpu.control = 0x027Fu;
    source.fpu.status = 0xFFu;
    source.fpu.tag = 0xAAAAu;
    source.xmm[0][0] = 0x33333333u;
    source.mxcsr = 0;
    source.insns = 777;
    source.running = false;
    source.stop_why = "main-thread-stop";
    source.stop_kind = lift::HostStopKind::Trap;
    source.shim.last_error = 1234;
    source.shim.callback.active = true;
    source.shim.frame_dump = "dump";
    source.shim.max_frames = 9;
    source.host_call_depth.low = 0x1000u;
    source.host_call_depth.base = 0x2000u;
    source.host_call_depth.limit_addr = 0x1500u;
    source.host_call_depth.used_max = 0x800u;
    source.host_call_depth.limit = 0x40000u;
    source.host_call_depth.track = true;
    source.last_count = 5;
    source.last_head = 3;

    // ---- 装配：调用方线程 / 持令牌（幂等；第二次只更新 service 指针）----
    lift::guestToken().arm();
    lift::WinmmContext ctx;
    {
        const lift::GuestToken::Guard guard(lift::guestToken());
        std::string err;
        const bool ok = ctx.prepare(source, layout, f.mem, f.mem.host(source.fs_base), nullptr, &err);
        LIFT_CHECK(ok);
        if (!ok) {
            std::fprintf(stderr, "WinmmContext::prepare 失败：%s\n", err.c_str());
            return finish("winmm-second-context");
        }
        // 幂等：第二次必须成功且不再提交页面 / 再发 id。
        const std::uint32_t tid_once = ctx.threadId();
        LIFT_CHECK(ctx.prepare(source, layout, f.mem, f.mem.host(source.fs_base), nullptr, &err));
        LIFT_CHECK_EQ_U32(ctx.threadId(), tid_once);
    }
    LIFT_CHECK(ctx.prepared());

    // ---- 共享面 vs 私有面 ----
    LIFT_CHECK(ctx.cpu().mem == &f.mem);
    LIFT_CHECK(ctx.cpu().proc == f.cpu.proc);
    LIFT_CHECK(ctx.cpu().host == f.cpu.host);
    LIFT_CHECK(ctx.cpu().shims == f.cpu.shims);
    // ★ 复审 F3：`cs_table` 相等在两边都 null 时也成立；旧 `Machine::wire()` 恒接表
    //   （`machine.cpp:368`）⇒ 这里同时钉"表非空"（与 `winmm_cs.cpp` 同一条）。
    LIFT_CHECK(f.cpu.cs_table != nullptr);
    LIFT_CHECK(ctx.cpu().cs_table == f.cpu.cs_table);
    LIFT_CHECK(ctx.cpu().clock == f.cpu.clock);
    LIFT_CHECK(ctx.cpu().seh == &ctx.seh());
    LIFT_CHECK(ctx.cpu().calls == &ctx.calls());
    LIFT_CHECK(ctx.cpu().windows == nullptr);
    // ★ P3-1（2026-12-10 改写）：第二上下文不再有块缓存指针可泄漏 —— `X86::cache` /
    //   `cache_hooks` 已随解释器退役删除，这条数据竞争的前提**结构性消失**（不是断言被放宽）。
    LIFT_CHECK(!ctx.cpu().audio_feeder);
    LIFT_CHECK(!ctx.cpu().guest_thread_is_main);
    LIFT_CHECK(ctx.cpu().winmm == nullptr);  // P3：服务不接线

    // ---- 私有状态清场（设计 §1.2 #2）----
    // ★ ESP 是帧的一部分（下面单独断言落在 winmm 栈内）⇒ "8 GPR=0" 只对另外 7 个成立。
    for (int i = 0; i < 8; ++i) {
        if (i == lift::kEsp) continue;
        LIFT_CHECK_EQ_U32(ctx.cpu().r[i], 0u);
    }
    LIFT_CHECK_EQ_U32(ctx.cpu().eflags, 0x202u);
    LIFT_CHECK_EQ_U32(ctx.cpu().gs_base, 0u);
    LIFT_CHECK_EQ_U32(ctx.cpu().fpu.top, 0u);
    LIFT_CHECK_EQ_U32(ctx.cpu().fpu.control, 0x037Fu);
    LIFT_CHECK_EQ_U32(ctx.cpu().fpu.status, 0u);
    LIFT_CHECK_EQ_U32(ctx.cpu().fpu.tag, 0xFFFFu);
    LIFT_CHECK_EQ_U32(ctx.cpu().xmm[0][0], 0u);
    LIFT_CHECK_EQ_U32(ctx.cpu().mxcsr, 0x1F80u);
    LIFT_CHECK_EQ_U32(ctx.cpu().insns, 0u);
    LIFT_CHECK(ctx.cpu().running);
    LIFT_CHECK(ctx.cpu().stop_why == nullptr);
    LIFT_CHECK(ctx.cpu().stop_kind == lift::HostStopKind::None);
    LIFT_CHECK(ctx.cpu().host_stop_reason == nullptr);
    LIFT_CHECK_EQ_U32(ctx.cpu().shim.last_error, 0u);
    LIFT_CHECK(!ctx.cpu().shim.callback.active);
    LIFT_CHECK(ctx.cpu().shim.frame_dump.empty());
    LIFT_CHECK_EQ_U32(ctx.cpu().shim.max_frames, 0u);
    LIFT_CHECK_EQ_U32(ctx.cpu().shim.thread_handle, 0xFFFFFFFEu);
    LIFT_CHECK_EQ_U32(ctx.cpu().last_count, 0);
    LIFT_CHECK_EQ_U32(ctx.cpu().last_head, 0);
    // ★ host_call_depth = {}（P3 的 I6 假故障）：四个字段都必须归零。
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(ctx.cpu().host_call_depth.low), 0);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(ctx.cpu().host_call_depth.base), 0);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(ctx.cpu().host_call_depth.limit_addr), 0);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(ctx.cpu().host_call_depth.limit), 0);

    // ---- 线程身份 / fs / esp / TEB ----
    LIFT_CHECK_EQ_U32(ctx.fsBase(), layout.winmm_teb);
    LIFT_CHECK(ctx.esp() >= winmm_bottom && ctx.esp() < layout.winmm_stack_top);
    LIFT_CHECK_NE_U32(ctx.threadId(), f.cpu.shim.thread_id);
    LIFT_CHECK_EQ_U32(f.mem.rd32(layout.winmm_teb + 0x24u), ctx.threadId());  // UniqueThread
    LIFT_CHECK_EQ_U32(f.mem.rd32(layout.winmm_teb + 0x00u), 0xFFFFFFFFu);     // 自己的链头
    LIFT_CHECK_EQ_U32(f.mem.rd32(layout.winmm_teb + 0x04u), layout.winmm_stack_top);
    LIFT_CHECK_EQ_U32(f.mem.rd32(layout.winmm_teb + 0x08u), winmm_bottom);
    LIFT_CHECK_EQ_U32(f.mem.rd32(layout.winmm_teb + 0x18u), layout.winmm_teb);
    LIFT_CHECK_EQ_U32(f.mem.rd32(layout.winmm_teb + 0x2Cu), layout.winmm_tls_array);
    // 进程级字段从主 TEB 拷贝保留（设计 §1.2 #5 的验收判据）。
    LIFT_CHECK_EQ_U32(f.mem.rd32(layout.winmm_teb + 0x20u), 0x00001000u);
    LIFT_CHECK_EQ_U32(f.mem.rd32(layout.winmm_teb + 0x30u), layout.peb_ea);

    // 三页的区域身份（谁提交 / 什么 kind / 什么名字）。
    const lift::Region* r_teb = f.mem.regionOf(layout.winmm_teb);
    const lift::Region* r_tls = f.mem.regionOf(layout.winmm_tls_array);
    const lift::Region* r_stack = f.mem.regionOf(layout.winmm_stack_top - 4u);
    LIFT_CHECK(r_teb != nullptr && r_tls != nullptr && r_stack != nullptr);
    if (r_teb != nullptr && r_tls != nullptr && r_stack != nullptr) {
        LIFT_CHECK(std::strcmp(r_teb->name, "winmm-teb") == 0);
        LIFT_CHECK(std::strcmp(r_tls->name, "winmm-tls") == 0);
        LIFT_CHECK(std::strcmp(r_stack->name, "winmm-stack") == 0);
        LIFT_CHECK(r_teb->kind == lift::RegionKind::Teb);
        LIFT_CHECK(r_tls->kind == lift::RegionKind::Teb);
        LIFT_CHECK(r_stack->kind == lift::RegionKind::Stack);
    }

    // ---- P3-6：每上下文一台 `Seh`（空链上 raiseCount 不增；C-2 再铺假链）----
    LIFT_CHECK(&lift::sehOf(ctx.cpu()) == &ctx.seh());
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(ctx.seh().raiseCount()), 0u);
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(f.seh().raiseCount()), 0u);

    // ---- 入口初值 + 帧（设计 §1.5；P3 的 §1.5 断言）----
    {
        g_current_case = "winmm-second-context/entry";
        lift::WinmmTimerFire fire;
        fire.id = 0x1234u;
        fire.proc = 0x00401234u;
        fire.user = 0xCAFEBABEu;
        fire.resolution = 1u;
        fire.period_ms = 0u;
        fire.oneshot = true;
        std::string err;
        // 先把私有面写脏：beginFrame 必须重新给初值。
        for (std::uint32_t& reg : ctx.cpu().r) reg = 0x55555555u;
        ctx.cpu().eflags = 0;
        ctx.cpu().fpu.top = 5;
        ctx.cpu().xmm[1][1] = 0x66666666u;
        ctx.cpu().mxcsr = 0;
        LIFT_CHECK(ctx.beginFrame(fire, lift::kTimerCallbackReturnEa, &err));
        // 7 个通用寄存器归零；ESP 由帧决定（下一行断言 top-24）。
        for (int i = 0; i < 8; ++i) {
            if (i == lift::kEsp) continue;
            LIFT_CHECK_EQ_U32(ctx.cpu().r[i], 0u);
        }
        LIFT_CHECK_EQ_U32(ctx.cpu().eflags, 0x202u);
        LIFT_CHECK_EQ_U32(ctx.cpu().fpu.top, 0u);
        LIFT_CHECK_EQ_U32(ctx.cpu().fpu.tag, 0xFFFFu);
        LIFT_CHECK_EQ_U32(ctx.cpu().fpu.control, 0x037Fu);
        for (int i = 0; i < 8; ++i)
            for (int j = 0; j < 4; ++j) LIFT_CHECK_EQ_U32(ctx.cpu().xmm[i][j], 0u);
        LIFT_CHECK_EQ_U32(ctx.cpu().mxcsr, 0x1F80u);
        LIFT_CHECK_EQ_U32(ctx.esp(), layout.winmm_stack_top - 24u);
        LIFT_CHECK_EQ_U32(ctx.cpu().eip, fire.proc);
        LIFT_CHECK_EQ_U32(f.mem.rd32(ctx.esp() + 0u), lift::kTimerCallbackReturnEa);
        LIFT_CHECK_EQ_U32(f.mem.rd32(ctx.esp() + 4u), fire.id);
        LIFT_CHECK_EQ_U32(f.mem.rd32(ctx.esp() + 8u), 0u);
        LIFT_CHECK_EQ_U32(f.mem.rd32(ctx.esp() + 12u), fire.user);
        LIFT_CHECK_EQ_U32(f.mem.rd32(ctx.esp() + 16u), 0u);
        LIFT_CHECK_EQ_U32(f.mem.rd32(ctx.esp() + 20u), 0u);

        // endFrame：`retn 14h` 没弹齐 ⇒ 响亮失败（⛔ 不静默继续）。
        LIFT_CHECK(!ctx.endFrame(&err));
        LIFT_CHECK(!ctx.cpu().running);
        LIFT_CHECK(ctx.cpu().stop_kind == lift::HostStopKind::Trap);
        LIFT_CHECK(ctx.cpu().stop_why != nullptr);
        if (ctx.cpu().stop_why != nullptr) {
            LIFT_CHECK(std::strstr(ctx.cpu().stop_why, "esp") != nullptr);
        }
        // 摆齐之后必须成功（正常 `retn 14h` 的形状）。
        ctx.cpu().esp() = layout.winmm_stack_top;
        LIFT_CHECK(ctx.endFrame(&err));
        ctx.resetRun();
        LIFT_CHECK(ctx.cpu().running);
        LIFT_CHECK(ctx.cpu().stop_why == nullptr);
        LIFT_CHECK(ctx.cpu().stop_kind == lift::HostStopKind::None);
    }

    // ---- 第二 guest 上下文（worker 宿主线程）----
    g_current_case = "winmm-second-context/worker";
    ShimOnlyRunner runner{ctx};
    const std::thread::id main_id = std::this_thread::get_id();
    const std::uint32_t data_ea = f.zero(8);
    LIFT_CHECK(data_ea != 0);
    f.mem.wr32(data_ea + 0u, 0xAAAAAAAAu);
    f.mem.wr32(data_ea + 4u, 0xAAAAAAAAu);

    struct WorkerOut {
        bool other_thread = false;
        std::uint32_t fs_base = 0;
        std::uint32_t esp = 0;
        std::uint32_t thread_id = 0;
        std::uint32_t get_current_thread_id = 0;
        std::uint32_t get_current_thread = 0;
        bool ok = false;
        std::string err;
    } out;

    std::thread worker([&] {
        out.other_thread = std::this_thread::get_id() != main_id;
        out.fs_base = ctx.fsBase();
        out.esp = ctx.esp();
        out.thread_id = ctx.threadId();
        bool ok = true;
        std::string err;
        if (runner.run(*def_tid, {}, kShimReturnEa, &err)) {
            out.get_current_thread_id = ctx.cpu().eax();
        } else {
            ok = false;
        }
        if (runner.runById(def_thread->id, {}, kShimReturnEa, &err)) {
            out.get_current_thread = ctx.cpu().eax();
        } else {
            ok = false;
        }
        if (!runner.run(*def_tls_set, {1u, 0xDEADBEEFu}, kShimReturnEa, &err)) ok = false;
        if (!runner.run(*def_qpc, {data_ea}, kShimReturnEa, &err)) ok = false;
        out.ok = ok;
        out.err = err;
    });
    worker.join();

    LIFT_CHECK(out.ok);
    if (!out.ok) std::fprintf(stderr, "ShimOnlyRunner 失败：%s\n", out.err.c_str());
    LIFT_CHECK(out.other_thread);
    LIFT_CHECK_EQ_U32(out.fs_base, layout.winmm_teb);
    LIFT_CHECK(out.esp >= winmm_bottom);
    LIFT_CHECK(out.esp < layout.winmm_stack_top);
    LIFT_CHECK_NE_U32(out.get_current_thread_id, f.cpu.shim.thread_id);  // != 主 id
    LIFT_CHECK_EQ_U32(out.get_current_thread_id, out.thread_id);          // == winmm id
    LIFT_CHECK_EQ_U32(out.get_current_thread, 0xFFFFFFFEu);               // 伪句柄常量

    // ---- TLS 每线程：winmm 的槽有值，主的槽不变 ----
    LIFT_CHECK_EQ_U32(f.mem.rd32(layout.winmm_tls_array + 4u), 0xDEADBEEFu);
    LIFT_CHECK_EQ_U32(f.mem.rd32(layout.tls_array_ea + 4u), 0u);
    LIFT_CHECK_EQ_U32(f.invoke("kernel32", "TlsGetValue", {1u}), 0u);  // 主线程读不到 winmm 的值

    // ---- 共享内存正向证据：winmm 写的 boot 内存主线程看得到（P1-8）----
    LIFT_CHECK_NE_U32(f.mem.rd32(data_ea + 0u), 0xAAAAAAAAu);
    LIFT_CHECK_NE_U32(f.mem.rd32(data_ea + 4u), 0xAAAAAAAAu);

    // ---- 令牌不变式 ----
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(lift::guestToken().violations()), 0);
    LIFT_CHECK(lift::guestToken().maxConcurrent() <= 1);

    return finish("winmm-second-context");
}
