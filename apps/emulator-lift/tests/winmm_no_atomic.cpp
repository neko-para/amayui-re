// emulator-lift · C2 原子硬闸（winmm 设计 v2 §1.7；P3 的 C-3；CTest `winmm-no-atomic`，pure 档）
//
// 判据（红了意味着什么）：
//   ① **闸函数本身**：非主线程 / 非音频 feeder 的 `X86` 过 `guestAtomicGate` ⇒ `running=false`、
//      `stop_kind=Trap`、静态 `stop_why`（含「原子」）、`atomic_stop_ea/api` 点名目标；
//      主线程 / `audio_feeder` ⇒ 返回 true 且**五个读数逐位不变**（快照比较）。
//   ② **`InterlockedIncrement` 的真实 shim 路径**：winmm 上下文（`guest_thread_is_main=false`）
//      调它 ⇒ 响亮停且**在 RMW 之前**（guest 内存仍是 0）；主线程调它 ⇒ 返回值照旧（1）且内存变 1。
//   ③ `guestToken().violations() == 0`。
//
// ★ 覆盖边界（P0b 2C-B 缩水）：原先的「③ `lock xadd` 真 guest 指令」已**删** —— 它靠
//   `Machine::placeCode` + `Machine::run` 执行一段合成机器码，解释器退役后没有这个执行面
//   （⛔ 不为它建执行器）。`lock` / `xchg [mem]` 的**谓词**仍由本文件 ① 的 `guestAtomicKindOf`
//   断言；AOT 侧自 2026-12-04 起把原子 RMW **inline 发射**并在站点前发 C2 闸（`@lift_stop(..., i32 9)` /
//   `kLiftStopAtomic`），`tests/atomic_inline.cpp`（CTest `lift-atomic-inline`）检查生成物 IR 的形状
//   （闸的条件来自 `cpu` 的两个 bool、冷块调 `lift_stop`）。⚠ 那条是 **IR 断言**，不是端到端：AOT 的
//   winmm 第二上下文仍没有跑合成的 `lock xadd`（`lift-ops-diff` 的 `lock cmpxchg @ 0x004EACA0` 是主线程、
//   证明"语义不变"）。
//
// ★ 夹具（P0b 2C-B）：`BareFixture`（`initMainTeb()` 走 `setupProcessStructures`，与
//   `Machine::prepare()` 同一条生产路径）+ `WinmmContext::prepare`。⛔ 不实例化 `Machine`、
//   ⛔ 不跑 guest 字节。零资产：不读 AGE.EXE / LFS / 安装树，不碰 GPU / 窗口。
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

#include "check.h"
#include "fake_x86.h"
#include "core/guest_atomic.h"
#include "core/guest_token.h"
#include "win32-obj/winmm_context.h"
#include "win32-shim/register.h"

namespace {

constexpr std::uint32_t kShimReturnEa = lift_fixture::kSentinel;

bool mentionsAtomic(const char* s) { return s != nullptr && std::strstr(s, "原子") != nullptr; }

struct GateReadings {
    bool running = false;
    lift::HostStopKind stop_kind = lift::HostStopKind::None;
    const char* stop_why = nullptr;
    std::uint32_t atomic_stop_ea = 0;
    const char* atomic_stop_api = nullptr;
};

GateReadings readingsOf(const lift::X86& cpu) {
    GateReadings r;
    r.running = cpu.running;
    r.stop_kind = cpu.stop_kind;
    r.stop_why = cpu.stop_why;
    r.atomic_stop_ea = cpu.atomic_stop_ea;
    r.atomic_stop_api = cpu.atomic_stop_api;
    return r;
}

// 主线程 / 音频 feeder 的"没改任何读数" = 这五个字段逐位相同（字符串按指针比较，判据里是静态字面量）。
void checkUntouched(const GateReadings& before, const lift::X86& cpu) {
    LIFT_CHECK(before.running == cpu.running);
    LIFT_CHECK(before.stop_kind == cpu.stop_kind);
    LIFT_CHECK(before.stop_why == cpu.stop_why);
    LIFT_CHECK_EQ_U32(before.atomic_stop_ea, cpu.atomic_stop_ea);
    LIFT_CHECK(before.atomic_stop_api == cpu.atomic_stop_api);
}

}  // namespace

int main() {
    using namespace lift_test;

    lift_fixture::Bare f;
    LIFT_CHECK(f.ok);
    if (!f.ok) return finish("winmm-no-atomic");

    lift::registerKernel32Shims(f.shims);
    lift::registerBootstrapShims(f.shims);

    // =================================================================================
    // 夹具：主 TEB + 第二上下文（P3 的 C-1 形状）
    // =================================================================================
    g_current_case = "winmm-no-atomic/prepare";
    if (!f.initMainTeb()) {
        LIFT_CHECK(false);
        return finish("winmm-no-atomic");
    }
    const lift::GuestLayout& layout = f.layout;

    lift::guestToken().arm();
    lift::X86 source = f.cpu;
    // 故意写脏两个诊断字段：`prepare` 必须清掉（⛔ 不把主线程上一轮的 EA / API 带进第二上下文）。
    source.atomic_stop_ea = 0xDEADBEEFu;
    source.atomic_stop_api = "stale-main-api";

    lift::WinmmContext ctx;
    {
        const lift::GuestToken::Guard guard(lift::guestToken());
        std::string err;
        const bool ok = ctx.prepare(source, layout, f.mem, nullptr, nullptr, &err);
        LIFT_CHECK(ok);
        if (!ok) {
            std::fprintf(stderr, "WinmmContext::prepare 失败：%s\n", err.c_str());
            return finish("winmm-no-atomic");
        }
    }
    LIFT_CHECK(ctx.prepared());
    LIFT_CHECK(!ctx.cpu().guest_thread_is_main);
    LIFT_CHECK(!ctx.cpu().audio_feeder);
    LIFT_CHECK_EQ_U32(ctx.cpu().atomic_stop_ea, 0u);       // prepare 清场
    LIFT_CHECK(ctx.cpu().atomic_stop_api == nullptr);

    // =================================================================================
    // ① 闸函数本身 + 谓词
    // =================================================================================
    g_current_case = "winmm-no-atomic/gate";

    // 谓词：`lock` + 有写副作用的 RMW；`xchg` 带内存；`bt` 只读 / 无 `lock` 不命中。
    {
        lift::Insn in;
        lift::GuestAtomicKind kind = lift::GuestAtomicKind::Interlocked;

        in.op = lift::Op::Xadd;
        in.lock = true;
        LIFT_CHECK(lift::guestAtomicKindOf(in, &kind));
        LIFT_CHECK(kind == lift::GuestAtomicKind::LockPrefix);

        in.lock = false;
        LIFT_CHECK(!lift::guestAtomicKindOf(in, &kind));  // 裸 xadd 不是原子

        in.op = lift::Op::Bt;
        in.lock = true;  // 非法组合；只读 op 不得进闸（G5）
        LIFT_CHECK(!lift::guestAtomicKindOf(in, &kind));

        in.op = lift::Op::Xchg;
        in.lock = false;
        in.ops[0].kind = lift::OpKind::Reg;
        in.ops[1].kind = lift::OpKind::Mem;
        LIFT_CHECK(lift::guestAtomicKindOf(in, &kind));
        LIFT_CHECK(kind == lift::GuestAtomicKind::XchgMem);

        in.ops[1].kind = lift::OpKind::Reg;
        LIFT_CHECK(!lift::guestAtomicKindOf(in, &kind));  // 寄存器-寄存器 xchg 不是原子
    }

    // 非主线程 / 非音频 feeder ⇒ 响亮停 + 点名 EA / API。
    {
        lift::X86 winmm = f.cpu;
        winmm.guest_thread_is_main = false;
        winmm.audio_feeder = false;
        winmm.running = true;
        winmm.stop_why = nullptr;
        winmm.stop_kind = lift::HostStopKind::None;
        winmm.atomic_stop_ea = 0;
        winmm.atomic_stop_api = nullptr;

        LIFT_CHECK(!lift::guestAtomicGate(winmm, 0x00401234u,
                                          lift::GuestAtomicKind::LockPrefix, nullptr));
        LIFT_CHECK(!winmm.running);
        LIFT_CHECK(winmm.stop_kind == lift::HostStopKind::Trap);
        LIFT_CHECK(mentionsAtomic(winmm.stop_why));
        LIFT_CHECK_EQ_U32(winmm.atomic_stop_ea, 0x00401234u);
        LIFT_CHECK(winmm.atomic_stop_api == nullptr);

        const char* api_literal = "InterlockedIncrement";
        LIFT_CHECK(!lift::guestAtomicGate(winmm, 0x00401238u,
                                          lift::GuestAtomicKind::Interlocked, api_literal));
        LIFT_CHECK_EQ_U32(winmm.atomic_stop_ea, 0x00401238u);
        LIFT_CHECK(winmm.atomic_stop_api == api_literal);  // 静态字面量，按指针相同
    }

    // 主线程 ⇒ 放行且**一个读数都不改**。
    {
        lift::X86 main = f.cpu;
        main.guest_thread_is_main = true;
        main.audio_feeder = false;
        main.running = true;
        main.stop_why = nullptr;
        main.stop_kind = lift::HostStopKind::None;
        main.atomic_stop_ea = 0x11111111u;
        main.atomic_stop_api = nullptr;
        const GateReadings before = readingsOf(main);

        LIFT_CHECK(lift::guestAtomicGate(main, 0x00401234u,
                                         lift::GuestAtomicKind::LockPrefix, nullptr));
        checkUntouched(before, main);
    }

    // 音频 feeder ⇒ 显式豁免（P3-2；这里故意让 `guest_thread_is_main=false`，证明音频那条判据
    // 自己就够，⛔ 不是靠主线程标志的巧合）。
    {
        lift::X86 audio = f.cpu;
        audio.guest_thread_is_main = false;
        audio.audio_feeder = true;
        audio.running = true;
        audio.stop_why = nullptr;
        audio.stop_kind = lift::HostStopKind::None;
        audio.atomic_stop_ea = 0x22222222u;
        audio.atomic_stop_api = nullptr;
        const GateReadings before = readingsOf(audio);

        LIFT_CHECK(lift::guestAtomicGate(audio, 0x00401234u, lift::GuestAtomicKind::XchgMem, nullptr));
        checkUntouched(before, audio);
    }

    // =================================================================================
    // ② 真实 `InterlockedIncrement` shim 路径
    // =================================================================================
    g_current_case = "winmm-no-atomic/interlocked-increment";
    const std::uint32_t interlocked_data = f.u32(0);
    LIFT_CHECK(interlocked_data != 0);
    lift::ShimDef* def_inc = f.shims.findMutable("kernel32", "InterlockedIncrement");
    LIFT_CHECK(def_inc != nullptr);
    if (def_inc == nullptr) return finish("winmm-no-atomic");
    LIFT_CHECK(f.use("InterlockedIncrement") != 0);  // 发一个唯一桩 EA（runShimOnly 会写进 eip）
    LIFT_CHECK_MEM_U32(f.mem, interlocked_data, 0u);

    // winmm 上下文（`guest_thread_is_main=false`）⇒ 响亮停，且**在 RMW 之前**（内存仍是 0）。
    {
        std::string err;
        LIFT_CHECK(ctx.runShimOnly(*def_inc, {interlocked_data}, kShimReturnEa, &err));
        if (!err.empty()) std::fprintf(stderr, "runShimOnly：%s\n", err.c_str());
        LIFT_CHECK(!ctx.cpu().running);
        LIFT_CHECK(ctx.cpu().stop_kind == lift::HostStopKind::Trap);
        LIFT_CHECK(mentionsAtomic(ctx.cpu().stop_why));
        LIFT_CHECK_EQ_U32(ctx.cpu().atomic_stop_ea, interlocked_data);
        LIFT_CHECK(ctx.cpu().atomic_stop_api != nullptr);
        if (ctx.cpu().atomic_stop_api != nullptr)
            LIFT_CHECK(std::strcmp(ctx.cpu().atomic_stop_api, "InterlockedIncrement") == 0);
        LIFT_CHECK_MEM_U32(f.mem, interlocked_data, 0u);  // 闸在 rd32/wr32 之前
    }

    // `resetRun` 也必须清诊断字段（同一份 stop 生命周期）。
    ctx.resetRun();
    LIFT_CHECK(ctx.cpu().running);
    LIFT_CHECK_EQ_U32(ctx.cpu().atomic_stop_ea, 0u);
    LIFT_CHECK(ctx.cpu().atomic_stop_api == nullptr);

    // 主线程 ⇒ 行为不变：返回新值 1、内存变 1、不停。
    {
        f.cpu.guest_thread_is_main = true;
        f.cpu.running = true;
        f.cpu.stop_kind = lift::HostStopKind::None;
        LIFT_CHECK_EQ_U32(f.invoke("kernel32", "InterlockedIncrement", {interlocked_data}), 1u);
        LIFT_CHECK_MEM_U32(f.mem, interlocked_data, 1u);
        LIFT_CHECK(f.cpu.running);
    }

    // =================================================================================
    // ③ 令牌不变式
    // =================================================================================
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(lift::guestToken().violations()), 0);
    LIFT_CHECK(lift::guestToken().maxConcurrent() <= 1);

    return finish("winmm-no-atomic");
}
