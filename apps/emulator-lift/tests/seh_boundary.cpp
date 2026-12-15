// emulator-lift · S4b：`pumpSeh` 的"展开不许跨宿主 guest 回调帧"判据的 **pure 夹具**
//
// 真源：需求单 `REQ-01M9R2K7WSF01NZ7FY34ZSXH1B`（S4b ①②）· 设计 `docs/03-emulator/aot-function-abi-design.md`
// §13.3.4 / §6.1 · 实现 `src/core/guest_call.{h,cpp}` + `src/aot/seh_boundary.{h,cpp}` ·
// 接线 `AotHost::pumpSeh`（`src/aot/aot_run.cpp`）。
//
// ★ 为什么要夹具（取证见 `.tmp/radical-aot/p35/seh-route.md`）：
//   ① 唯一真 raise 的具名路由（`--plugin routes/quit-at-title.ts` = CTest `aot-quit-exit`）在**主循环**里
//      raise，那时 `GuestCallStack` **没有帧** ⇒ `if (calls_.active())` 之后那段判据一次也不执行；
//   ② "在 guest 里造访问违例"是 guest fault `_Exit(3)`，**不进** SEH 泵；
//   ③ "槽被改写"更不是游戏行为。
//   ⇒ 这两档（槽值不符 / 找不到槽）**只有夹具能造**。本文件把判据本体（`aot::sehBoundaryOf`）与
//     它的输入（`GuestCallStack` 的登记语义）一起钉住；⛔ 不跑 exe、⛔ 不读游戏数据。
//
// ★ 判据（红了意味着什么）：`pumpSeh` 的边界判据退化成**静默放行**（展开跨宿主帧 / 槽被改写仍继续跑），
//   或者同步调用帧被 `resume()` 静默弹掉（那是"同步帧没有续延"这条合同被破坏）。
// ★ 本文件**不执行**任何 guest 指令：`BareFixture` 只提供 `GuestMemory` / `X86` / `GuestCallStack`。
// ⛔ 不要拿"真跑一遍 boot-240 没崩"当守卫（那两档到不了，见上）。
#include <cstdint>
#include <string>

#include "aot/seh_boundary.h"
#include "check.h"
#include "core/guest_call.h"
#include "fake_x86.h"

namespace {

using lift::aot::sehBoundaryOf;
using lift::aot::SehBoundaryKind;
using lift_fixture::Bare;

constexpr std::uint32_t kCallee = 0x00401000u;
// 桩页发号形状的同步帧哨兵：非零，且**不等于** `kContinuationEa`（两类帧的槽值本来就不同）。
constexpr std::uint32_t kSyncSentinel = 0x7FFE2400u;
constexpr std::uint32_t kRewriteValue = 0xDEADBEEFu;

bool noopContinuation(lift::X86&, std::uint32_t, std::uint32_t* shim_result) {
    if (shim_result != nullptr) *shim_result = 0;
    return true;
}

// =====================================================================================
// ① `pushSyncFrame` / `popSyncFrame` / `innermostBoundary`：**哨兵就是登记的那个**
// =====================================================================================
void caseSyncFrameRegistration() {
    lift_test::g_current_case = "seh-boundary/sync-frame-registration";
    Bare f;
    LIFT_CHECK(f.ok);
    if (!f.ok) return;

    const std::uint32_t slot = f.layout.stack_top - 0x40u;
    const std::uint32_t entry = f.layout.stack_top - 0x30u;  // shim 入口 ESP（≠ 边界槽）
    const std::uint32_t sentinel = kSyncSentinel;
    // `pushSyncFrame` **不写**内存（哨兵由发起方写：`lift_abi.cpp` 的 `callGuestSync`，IR 再写一遍同值）
    // ⇒ 夹具自己写，这正是"登记的槽值 == 现场值"的前提。
    f.mem.wr32(slot, sentinel);

    std::string err;
    LIFT_CHECK(f.guest_calls_.pushSyncFrame(f.cpu, "test-sync", slot, entry, sentinel, &err));
    LIFT_CHECK(err.empty());
    LIFT_CHECK(f.guest_calls_.active());
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.guest_calls_.depth()), 1);

    std::uint32_t got = 0;
    LIFT_CHECK_EQ_U32(f.guest_calls_.innermostBoundary(&got), slot);
    LIFT_CHECK_EQ_U32(got, sentinel);                                   // ① 登记值就是哨兵
    LIFT_CHECK_EQ_U32(f.guest_calls_.innermostBoundary(nullptr), slot);  // 出参可为 nullptr
    LIFT_CHECK_MEM_U32(f.mem, slot, sentinel);                          // 现场值 == 登记值

    std::uint32_t boundary = 0;
    std::uint32_t expect = 0;
    LIFT_CHECK(sehBoundaryOf(f.mem, f.guest_calls_, f.layout.stack_top, &boundary, &expect) ==
               SehBoundaryKind::Found);
    LIFT_CHECK_EQ_U32(boundary, slot);
    LIFT_CHECK_EQ_U32(expect, sentinel);

    f.guest_calls_.popSyncFrame();
    LIFT_CHECK(!f.guest_calls_.active());
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.guest_calls_.depth()), 0);
    got = 0xFFFFFFFFu;
    LIFT_CHECK_EQ_U32(f.guest_calls_.innermostBoundary(&got), 0u);
    LIFT_CHECK_EQ_U32(got, 0u);  // 空登记：出参被清成 0（⛔ 留着上一次的值）
}

// =====================================================================================
// ② 旧帧（`start()`，槽 = `kContinuationEa`）与同步帧**嵌套**时取**最内层**（LIFO）
// =====================================================================================
void caseNestedLifo() {
    lift_test::g_current_case = "seh-boundary/nested-lifo";
    Bare f;
    LIFT_CHECK(f.ok);
    if (!f.ok) return;

    // 旧帧：`start()` 自己在 `[esp]` 写 `kContinuationEa`。esp 选在栈顶下方 0x10，
    // 让 `resume()` 的 `saved_esp + cleanup` 仍落在栈内（不是判据，只是为了现场自洽）。
    f.cpu.esp() = f.layout.stack_top - 0x10u;
    f.mem.wr32(f.cpu.esp(), lift_fixture::kSentinel);
    std::string err;
    LIFT_CHECK(f.guest_calls_.start(f.cpu, kCallee, {1u, 2u}, 4u + 2u * 4u, "test-old",
                                    noopContinuation, &err));
    LIFT_CHECK(err.empty());
    const std::uint32_t old_esp = f.layout.stack_top - 0x10u - (4u + 2u * 4u);
    std::uint32_t got = 0;
    LIFT_CHECK_EQ_U32(f.guest_calls_.innermostBoundary(&got), old_esp);
    LIFT_CHECK_EQ_U32(got, lift::GuestCallStack::kContinuationEa);
    LIFT_CHECK_MEM_U32(f.mem, old_esp, lift::GuestCallStack::kContinuationEa);
    LIFT_CHECK(sehBoundaryOf(f.mem, f.guest_calls_, f.layout.stack_top, &got) ==
               SehBoundaryKind::Found);

    // 同步帧更内层（esp 更低）⇒ 最内层必须是同步帧，不是旧帧。
    const std::uint32_t sync_slot = old_esp - 0x20u;
    f.mem.wr32(sync_slot, kSyncSentinel);
    LIFT_CHECK(f.guest_calls_.pushSyncFrame(f.cpu, "test-sync", sync_slot, sync_slot + 0x10u,
                                            kSyncSentinel, &err));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.guest_calls_.depth()), 2);
    LIFT_CHECK_EQ_U32(f.guest_calls_.innermostBoundary(&got), sync_slot);
    LIFT_CHECK_EQ_U32(got, kSyncSentinel);
    std::uint32_t boundary = 0;
    std::uint32_t expect = 0;
    LIFT_CHECK(sehBoundaryOf(f.mem, f.guest_calls_, f.layout.stack_top, &boundary, &expect) ==
               SehBoundaryKind::Found);
    LIFT_CHECK_EQ_U32(boundary, sync_slot);  // 取最内层
    LIFT_CHECK_EQ_U32(expect, kSyncSentinel);

    // `popSyncFrame` ⇒ 回到外层旧帧（它自己的边界槽 / 槽值都不变）。
    f.guest_calls_.popSyncFrame();
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.guest_calls_.depth()), 1);
    LIFT_CHECK_EQ_U32(f.guest_calls_.innermostBoundary(&got), old_esp);
    LIFT_CHECK_EQ_U32(got, lift::GuestCallStack::kContinuationEa);
    LIFT_CHECK(sehBoundaryOf(f.mem, f.guest_calls_, f.layout.stack_top, &boundary, &expect) ==
               SehBoundaryKind::Found);
    LIFT_CHECK_EQ_U32(boundary, old_esp);
}

// =====================================================================================
// ③ `resume()` 遇到同步帧 ⇒ **响亮错**（⛔ 不是静默 pop）
// =====================================================================================
void caseResumeOnSyncIsLoud() {
    lift_test::g_current_case = "seh-boundary/resume-on-sync-is-loud";
    Bare f;
    LIFT_CHECK(f.ok);
    if (!f.ok) return;

    const std::uint32_t slot = f.layout.stack_top - 0x40u;
    f.mem.wr32(slot, kSyncSentinel);
    std::string err;
    LIFT_CHECK(f.guest_calls_.pushSyncFrame(f.cpu, "test-sync", slot, slot + 0x10u, kSyncSentinel,
                                            &err));

    // guest 跳到了续延桩（同步帧永远没有续延哨兵）⇒ 必须失败并点名"同步调用帧"。
    f.cpu.eip = lift::GuestCallStack::kContinuationEa;
    f.cpu.eax() = 0;
    const bool ok = f.guest_calls_.resume(f.cpu, &err);
    LIFT_CHECK(!ok);
    LIFT_CHECK(err.find("同步调用帧") != std::string::npos);
    // ⛔ 不许静默 pop：帧还在、边界还指着它。
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.guest_calls_.depth()), 1);
    LIFT_CHECK(f.guest_calls_.active());
    std::uint32_t got = 0;
    LIFT_CHECK_EQ_U32(f.guest_calls_.innermostBoundary(&got), slot);
    LIFT_CHECK_EQ_U32(got, kSyncSentinel);
    // 同一份状态仍被判据认成 Found（失败只属于 resume，不污染边界登记）。
    LIFT_CHECK(sehBoundaryOf(f.mem, f.guest_calls_, f.layout.stack_top, &got) ==
               SehBoundaryKind::Found);
}

// =====================================================================================
// ④ `sehBoundaryOf` 三态：正常 ⇒ Found；槽值被改写 ⇒ SlotMismatch；空登记 ⇒ NoBoundary
// =====================================================================================
void caseThreeStates() {
    lift_test::g_current_case = "seh-boundary/three-states";
    {
        Bare f;
        LIFT_CHECK(f.ok);
        if (!f.ok) return;
        const std::uint32_t slot = f.layout.stack_top - 0x40u;
        f.mem.wr32(slot, kSyncSentinel);
        std::string err;
        LIFT_CHECK(f.guest_calls_.pushSyncFrame(f.cpu, "test-sync", slot, slot + 0x10u,
                                                kSyncSentinel, &err));

        std::uint32_t boundary = 0;
        std::uint32_t expect = 0;
        // ① 正常 ⇒ Found + 正确边界。
        LIFT_CHECK(sehBoundaryOf(f.mem, f.guest_calls_, f.layout.stack_top, &boundary, &expect) ==
                   SehBoundaryKind::Found);
        LIFT_CHECK_EQ_U32(boundary, slot);
        LIFT_CHECK_EQ_U32(expect, kSyncSentinel);

        // ② 槽值被改写 ⇒ **SlotMismatch**（`pumpSeh` 的"响亮停那一档"）。
        f.mem.wr32(slot, kRewriteValue);
        boundary = 0;
        expect = 0;
        LIFT_CHECK(sehBoundaryOf(f.mem, f.guest_calls_, f.layout.stack_top, &boundary, &expect) ==
                   SehBoundaryKind::SlotMismatch);
        LIFT_CHECK_EQ_U32(boundary, slot);          // 响亮停要打印这个槽
        LIFT_CHECK_EQ_U32(expect, kSyncSentinel);   // 以及"本来该是什么"
    }
    {
        // ③ 空登记 ⇒ NoBoundary。这里造的是**病态帧**：`start()` 在 `esp == need` 时算出的
        //    `frame_esp == 0`（需要提交 page 0 才建得出来）⇒ `active()` 为真但边界槽是 0。
        //    `pumpSeh` 对"有帧但拿不到槽"会响亮停（本用例只钉函数的三态）。
        Bare g;
        LIFT_CHECK(g.ok);
        if (!g.ok) return;
        LIFT_CHECK(g.mem.commit(0u, lift::GuestMemory::kPage, lift::RegionKind::Other,
                               "fixture-null-page"));
        g.cpu.esp() = 4u;
        g.mem.wr32(4u, lift_fixture::kSentinel);
        std::string err;
        LIFT_CHECK(g.guest_calls_.start(g.cpu, kCallee, {}, 0u, "test-zero-slot", noopContinuation,
                                        &err));
        LIFT_CHECK(g.guest_calls_.active());  // 真的**有帧**（不是"没帧"那种正常态）
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(g.guest_calls_.depth()), 1);
        std::uint32_t got = 0xFFFFFFFFu;
        LIFT_CHECK_EQ_U32(g.guest_calls_.innermostBoundary(&got), 0u);  // 病态帧：槽 EA = 0
        std::uint32_t boundary = 0xFFFFFFFFu;
        std::uint32_t expect = 0xFFFFFFFFu;
        LIFT_CHECK(sehBoundaryOf(g.mem, g.guest_calls_, g.layout.stack_top, &boundary, &expect) ==
                   SehBoundaryKind::NoBoundary);
        LIFT_CHECK_EQ_U32(boundary, 0u);
        LIFT_CHECK_EQ_U32(expect, 0u);
    }
}

// =====================================================================================
// ⑤ 退化：`stack_top` 边界 / 空栈 —— **越界登记不读内存**（含退提交页当"读了就炸"的证据）
// =====================================================================================
void caseStackTopDegenerate() {
    lift_test::g_current_case = "seh-boundary/stack-top-degenerate";
    Bare f;
    LIFT_CHECK(f.ok);
    if (!f.ok) return;

    // 槽落在**栈顶之上**（`pushSyncFrame` 只要求已提交 ⇒ 夹具显式提交一段栈外页）。
    const std::uint32_t outside = f.layout.stack_top + 0x1000u;
    LIFT_CHECK(f.mem.commit(outside, lift::GuestMemory::kPage, lift::RegionKind::Other,
                            "fixture-above-stack"));
    std::string err;
    f.mem.wr32(outside, kSyncSentinel);
    LIFT_CHECK(f.guest_calls_.pushSyncFrame(f.cpu, "test-above-stack", outside,
                                            f.layout.stack_top - 4u, kSyncSentinel, &err));

    // `stack_top` 是**排他**上界 ⇒ 这个槽不在栈里 ⇒ NoBoundary。把槽值改成不一致的：
    // 若实现"先读后判界"就会报 SlotMismatch（这一条断言就是"没有越过上界去读"的证据）。
    f.mem.wr32(outside, kRewriteValue);
    std::uint32_t boundary = 0xFFFFFFFFu;
    std::uint32_t expect = 0xFFFFFFFFu;
    LIFT_CHECK(sehBoundaryOf(f.mem, f.guest_calls_, f.layout.stack_top, &boundary, &expect) ==
               SehBoundaryKind::NoBoundary);
    LIFT_CHECK_EQ_U32(boundary, 0u);
    LIFT_CHECK_EQ_U32(expect, 0u);

    // 更强：把那一页**退提交**。若实现越界读了，平台 fault 会把进程打成 `_Exit(3)` ⇒ 用例红。
    f.mem.decommit(outside, lift::GuestMemory::kPage);
    LIFT_CHECK(sehBoundaryOf(f.mem, f.guest_calls_, f.layout.stack_top, &boundary, &expect) ==
               SehBoundaryKind::NoBoundary);
    LIFT_CHECK_EQ_U32(boundary, 0u);

    // 空栈（没有任何帧）⇒ 找不到（`pumpSeh` 里这是"不在回调里"的正常态，⛔ 不是响亮停那档）。
    f.guest_calls_.reset();
    LIFT_CHECK(sehBoundaryOf(f.mem, f.guest_calls_, f.layout.stack_top, &boundary, &expect) ==
               SehBoundaryKind::NoBoundary);
    LIFT_CHECK_EQ_U32(boundary, 0u);

    // 槽在界内、但**不是一个完整的 4 字节字**（栈顶下 2 字节）⇒ 同样 NoBoundary、同样不读。
    const std::uint32_t inner = f.layout.stack_top - 0x80u;
    f.mem.wr32(inner, kSyncSentinel);
    LIFT_CHECK(f.guest_calls_.pushSyncFrame(f.cpu, "test-edge", inner, inner + 0x10u,
                                            kSyncSentinel, &err));
    f.mem.wr32(inner, kRewriteValue);  // 读了就会是 SlotMismatch
    LIFT_CHECK(sehBoundaryOf(f.mem, f.guest_calls_, inner + 2u, &boundary, &expect) ==
               SehBoundaryKind::NoBoundary);
    LIFT_CHECK_EQ_U32(boundary, 0u);
    LIFT_CHECK(sehBoundaryOf(f.mem, f.guest_calls_, inner, &boundary, &expect) ==
               SehBoundaryKind::NoBoundary);  // boundary == stack_top ⇒ 越界
    LIFT_CHECK_EQ_U32(boundary, 0u);

    // `stack_top == 0` = 调用方没有栈上界（纯夹具退化档）：恢复真实槽值 ⇒ 仍按 Found 处理。
    f.mem.wr32(inner, kSyncSentinel);
    LIFT_CHECK(sehBoundaryOf(f.mem, f.guest_calls_, 0u, &boundary, &expect) ==
               SehBoundaryKind::Found);
    LIFT_CHECK_EQ_U32(boundary, inner);
    LIFT_CHECK_EQ_U32(expect, kSyncSentinel);
}

// =====================================================================================
// ⑥ `popSyncFrame` 失败必须**响亮**：空栈 / 顶帧不是同步帧 ⇒ false + err，⛔ 不 pop
// =====================================================================================
void casePopNonSyncIsLoud() {
    lift_test::g_current_case = "seh-boundary/pop-non-sync-is-loud";
    Bare f;
    LIFT_CHECK(f.ok);
    if (!f.ok) return;

    // ① 顶帧是旧 resume 帧（`start()` 压的）⇒ 同步帧不在它上面 ⇒ 失败，且**不动这个帧**。
    f.cpu.esp() = f.layout.stack_top - 0x10u;
    f.mem.wr32(f.cpu.esp(), lift_fixture::kSentinel);
    std::string err;
    LIFT_CHECK(f.guest_calls_.start(f.cpu, kCallee, {1u, 2u}, 4u + 2u * 4u, "test-old",
                                    noopContinuation, &err));
    LIFT_CHECK(err.empty());
    const std::uint32_t old_esp = f.layout.stack_top - 0x10u - (4u + 2u * 4u);
    err.clear();
    LIFT_CHECK(!f.guest_calls_.popSyncFrame(&err));
    LIFT_CHECK(!err.empty());
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.guest_calls_.depth()), 1);  // ⛔ 没有 pop
    std::uint32_t got = 0;
    LIFT_CHECK_EQ_U32(f.guest_calls_.innermostBoundary(&got), old_esp);       // 边界仍指旧帧
    LIFT_CHECK_EQ_U32(got, lift::GuestCallStack::kContinuationEa);

    // ② 空栈 ⇒ 同样 false + err（⛔ 不是"弹成功"，也⛔ 不是静默没事）。
    f.guest_calls_.reset();
    err.clear();
    LIFT_CHECK(!f.guest_calls_.popSyncFrame(&err));
    LIFT_CHECK(!err.empty());
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.guest_calls_.depth()), 0);

    // ③ 正常路径：同步帧在栈顶 ⇒ true + 栈清空（成功分支行为逐字不变）。
    const std::uint32_t slot = f.layout.stack_top - 0x40u;
    f.mem.wr32(slot, kSyncSentinel);
    err.clear();
    LIFT_CHECK(f.guest_calls_.pushSyncFrame(f.cpu, "test-sync", slot, slot + 0x10u, kSyncSentinel,
                                            &err));
    LIFT_CHECK(err.empty());
    err.clear();
    LIFT_CHECK(f.guest_calls_.popSyncFrame(&err));
    LIFT_CHECK(err.empty());
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.guest_calls_.depth()), 0);
}

// =====================================================================================
// ⑦ sync-SEH（REQ-01M9V0ENYTWBNYF4HTQW875CNJ）：按深度保留整链 / 混合帧拒收 / 整链原子注销
// =====================================================================================
void caseRetainChainMixedReject() {
    lift_test::g_current_case = "seh-boundary/retain-chain-mixed-reject";
    Bare f;
    LIFT_CHECK(f.ok);
    if (!f.ok) return;
    const std::uint32_t top = f.layout.stack_top;

    // ---- 旧帧在 base **之下**合法；base 之上含旧帧 ⇒ 拒绝且不部分标记 ----
    f.cpu.esp() = top - 0x10u;
    f.mem.wr32(f.cpu.esp(), lift_fixture::kSentinel);
    std::string err;
    LIFT_CHECK(f.guest_calls_.start(f.cpu, kCallee, {1u, 2u}, 4u + 2u * 4u, "test-old",
                                    noopContinuation, &err));
    LIFT_CHECK(err.empty());
    const std::uint32_t old_esp = top - 0x10u - (4u + 2u * 4u);
    const std::uint32_t sync_slot = old_esp - 0x20u;
    const std::uint32_t sync_entry = old_esp - 0x10u;
    f.mem.wr32(sync_slot, kSyncSentinel);
    LIFT_CHECK(f.guest_calls_.pushSyncFrame(f.cpu, "test-sync", sync_slot, sync_entry,
                                            kSyncSentinel, &err));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.guest_calls_.depth()), 2);

    err.clear();
    LIFT_CHECK(!f.guest_calls_.retainSyncFramesForSeh(1u, &err));  // 范围含旧帧
    LIFT_CHECK(!err.empty());
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.guest_calls_.depth()), 2);
    LIFT_CHECK(!f.guest_calls_.hasRetainedSehFrame());  // ⛔ 不部分标记
    LIFT_CHECK(!f.guest_calls_.hasRetainedSehChain());
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.guest_calls_.retainedSehCount()), 0);

    // 旧帧在 base 之下合法：只保留 index 1 的同步帧。
    err.clear();
    LIFT_CHECK(f.guest_calls_.retainSyncFramesForSeh(2u, &err));
    LIFT_CHECK(err.empty());
    LIFT_CHECK(f.guest_calls_.hasRetainedSehFrame());
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.guest_calls_.retainedSehCount()), 1);

    // ★ retained 顶帧不许被 `popSyncFrame` 静默弹掉。
    err.clear();
    LIFT_CHECK(!f.guest_calls_.popSyncFrame(&err));
    LIFT_CHECK(!err.empty());
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.guest_calls_.depth()), 2);

    // 整链注销只弹保留的同步帧；旧帧（base 之下）留下，边界语义不变。
    err.clear();
    LIFT_CHECK(f.guest_calls_.popRetainedSehFrame(&err));
    LIFT_CHECK(err.empty());
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.guest_calls_.depth()), 1);
    LIFT_CHECK(!f.guest_calls_.hasRetainedSehChain());
    std::uint32_t got = 0;
    LIFT_CHECK_EQ_U32(f.guest_calls_.innermostBoundary(&got), old_esp);
    LIFT_CHECK_EQ_U32(got, lift::GuestCallStack::kContinuationEa);
    err.clear();
    LIFT_CHECK(!f.guest_calls_.popRetainedSehFrame(&err));  // 没有链（顶帧是旧帧）
    LIFT_CHECK(!err.empty());

    // ---- 两条同步帧：先保留内层、再由外层扩展 base；from_depth 越界响亮失败 ----
    f.guest_calls_.reset();
    const std::uint32_t s1 = top - 0x60u;
    const std::uint32_t e1 = top - 0x50u;
    const std::uint32_t s2 = top - 0x80u;
    const std::uint32_t e2 = top - 0x70u;
    f.mem.wr32(s1, kSyncSentinel);
    f.mem.wr32(s2, kSyncSentinel);
    LIFT_CHECK(f.guest_calls_.pushSyncFrame(f.cpu, "test-sync-1", s1, e1, kSyncSentinel, &err));
    LIFT_CHECK(f.guest_calls_.pushSyncFrame(f.cpu, "test-sync-2", s2, e2, kSyncSentinel, &err));
    err.clear();
    LIFT_CHECK(!f.guest_calls_.retainSyncFramesForSeh(0u, &err));  // depth 0 非法
    LIFT_CHECK(!err.empty());
    err.clear();
    LIFT_CHECK(!f.guest_calls_.retainSyncFramesForSeh(3u, &err));  // > depth 非法
    LIFT_CHECK(!err.empty());
    LIFT_CHECK(!f.guest_calls_.hasRetainedSehChain());
    err.clear();
    LIFT_CHECK(f.guest_calls_.retainSyncFramesForSeh(2u, &err));  // base=1（内层）
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.guest_calls_.retainedSehCount()), 1);
    err.clear();
    LIFT_CHECK(f.guest_calls_.retainSyncFramesForSeh(1u, &err));  // base=0（外层扩展）
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.guest_calls_.retainedSehCount()), 2);

    // 新压一条**未保留**同步帧（另一个 in-flight 调用）：链不能越过它被注销（不部分 pop）。
    const std::uint32_t s3 = top - 0xA0u;
    const std::uint32_t e3 = top - 0x90u;
    f.mem.wr32(s3, kSyncSentinel);
    LIFT_CHECK(f.guest_calls_.pushSyncFrame(f.cpu, "test-sync-3", s3, e3, kSyncSentinel, &err));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.guest_calls_.depth()), 3);
    LIFT_CHECK(!f.guest_calls_.hasRetainedSehFrame());  // top 语义：顶帧未保留
    LIFT_CHECK(f.guest_calls_.hasRetainedSehChain());
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.guest_calls_.retainedSehCount()), 2);
    err.clear();
    LIFT_CHECK(!f.guest_calls_.popRetainedSehFrame(&err));  // 链没到栈顶 ⇒ 不部分 pop
    LIFT_CHECK(!err.empty());
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.guest_calls_.depth()), 3);
    // 正常注销新同步帧后，链才可整链注销。
    err.clear();
    LIFT_CHECK(f.guest_calls_.popSyncFrame(&err));
    LIFT_CHECK(err.empty());
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.guest_calls_.depth()), 2);
    err.clear();
    LIFT_CHECK(f.guest_calls_.popRetainedSehFrame(&err));
    LIFT_CHECK(err.empty());
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.guest_calls_.depth()), 0);
    LIFT_CHECK(!f.guest_calls_.hasRetainedSehChain());
}

// =====================================================================================
// ⑧ `reset()` 必须清保留链状态：旧 base 不能把下一个 run 的新帧错误纳入保留链
// =====================================================================================
void caseResetClearsChainState() {
    lift_test::g_current_case = "seh-boundary/reset-clears-chain";
    Bare f;
    LIFT_CHECK(f.ok);
    if (!f.ok) return;
    const std::uint32_t top = f.layout.stack_top;
    std::string err;
    // 旧 run：两条同步帧的链 base=0。
    const std::uint32_t a1 = top - 0x40u;
    const std::uint32_t a2 = top - 0x60u;
    f.mem.wr32(a1, kSyncSentinel);
    f.mem.wr32(a2, kSyncSentinel);
    LIFT_CHECK(f.guest_calls_.pushSyncFrame(f.cpu, "test-run1-1", a1, top - 0x30u, kSyncSentinel, &err));
    LIFT_CHECK(f.guest_calls_.pushSyncFrame(f.cpu, "test-run1-2", a2, top - 0x50u, kSyncSentinel, &err));
    err.clear();
    LIFT_CHECK(f.guest_calls_.retainSyncFramesForSeh(1u, &err));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.guest_calls_.retainedSehCount()), 2);

    f.guest_calls_.reset();  // run 边界
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.guest_calls_.depth()), 0);
    LIFT_CHECK(!f.guest_calls_.hasRetainedSehChain());
    LIFT_CHECK(!f.guest_calls_.hasRetainedSehFrame());
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.guest_calls_.retainedSehCount()), 0);

    // 新 run：两条同步帧，只从 depth=2 保留 ⇒ 只能保留内层（若旧 base=0 还在，会把外层也标上）。
    const std::uint32_t b1 = top - 0x80u;
    const std::uint32_t b2 = top - 0xA0u;
    f.mem.wr32(b1, kSyncSentinel);
    f.mem.wr32(b2, kSyncSentinel);
    LIFT_CHECK(f.guest_calls_.pushSyncFrame(f.cpu, "test-run2-1", b1, top - 0x70u, kSyncSentinel, &err));
    LIFT_CHECK(f.guest_calls_.pushSyncFrame(f.cpu, "test-run2-2", b2, top - 0x90u, kSyncSentinel, &err));
    err.clear();
    LIFT_CHECK(f.guest_calls_.retainSyncFramesForSeh(2u, &err));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.guest_calls_.retainedSehCount()), 1);
    err.clear();
    LIFT_CHECK(f.guest_calls_.popRetainedSehFrame(&err));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.guest_calls_.depth()), 1);  // 外层新帧仍活着
    std::uint32_t got = 0;
    LIFT_CHECK_EQ_U32(f.guest_calls_.innermostBoundary(&got), b1);
}

// =====================================================================================
// ⑨ 哨兵分类 + episode resolved/pending 迁移（纯 GuestCallStack 面）
// =====================================================================================
void caseSentinelClassification() {
    lift_test::g_current_case = "seh-boundary/sentinel-classification";
    Bare f;
    LIFT_CHECK(f.ok);
    if (!f.ok) return;
    const std::uint32_t top = f.layout.stack_top;
    const std::uint32_t slot = top - 0x40u;
    const std::uint32_t entry = top - 0x30u;
    f.mem.wr32(slot, kSyncSentinel);
    std::string err;
    const char* api = nullptr;
    std::uint32_t ent = 0;
    std::size_t dep = 0;

    // 空栈：None + 出参清 0（note* 无链时也必须安全 no-op）。
    f.guest_calls_.noteSyncSehPending();
    f.guest_calls_.noteSyncSehResolved();
    LIFT_CHECK(f.guest_calls_.classifySyncSentinel(kSyncSentinel, entry, &api, &ent, &dep) ==
               lift::SyncSentinelClass::None);
    LIFT_CHECK(api == nullptr);
    LIFT_CHECK_EQ_U32(ent, 0u);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(dep), 0);

    // 非 retained 同步帧 ⇒ None（不误标 SEH）。
    LIFT_CHECK(f.guest_calls_.pushSyncFrame(f.cpu, "test-sync", slot, entry, kSyncSentinel, &err));
    LIFT_CHECK(f.guest_calls_.classifySyncSentinel(kSyncSentinel, entry) ==
               lift::SyncSentinelClass::None);

    // retain ⇒ pending；resolved/pending 迁移；ESP ≠ 入口 ⇒ EspMismatch；槽值不同 ⇒ None。
    err.clear();
    LIFT_CHECK(f.guest_calls_.retainSyncFramesForSeh(1u, &err));
    LIFT_CHECK(f.guest_calls_.classifySyncSentinel(kSyncSentinel, entry, &api, &ent, &dep) ==
               lift::SyncSentinelClass::PostSehPending);
    LIFT_CHECK(api != nullptr && std::string(api) == "test-sync");
    LIFT_CHECK_EQ_U32(ent, entry);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(dep), 1);
    LIFT_CHECK(f.guest_calls_.classifySyncSentinel(kSyncSentinel, entry - 4u) ==
               lift::SyncSentinelClass::EspMismatch);
    api = nullptr;
    ent = 1u;
    dep = 9;
    LIFT_CHECK(f.guest_calls_.classifySyncSentinel(kSyncSentinel ^ 0x100u, entry, &api, &ent, &dep) ==
               lift::SyncSentinelClass::None);
    LIFT_CHECK(api == nullptr);
    LIFT_CHECK_EQ_U32(ent, 0u);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(dep), 0);
    f.guest_calls_.noteSyncSehResolved();
    LIFT_CHECK(f.guest_calls_.classifySyncSentinel(kSyncSentinel, entry) ==
               lift::SyncSentinelClass::PostSehResolved);
    f.guest_calls_.noteSyncSehPending();
    LIFT_CHECK(f.guest_calls_.classifySyncSentinel(kSyncSentinel, entry) ==
               lift::SyncSentinelClass::PostSehPending);
    f.guest_calls_.noteSyncSehResolved();
    // noteResolved 不是 pop：帧仍在，直到整链注销。
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.guest_calls_.depth()), 1);
    err.clear();
    LIFT_CHECK(f.guest_calls_.popRetainedSehFrame(&err));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.guest_calls_.depth()), 0);

    // 旧 resume 帧（非同步）在栈顶 ⇒ None（⛔ 不被误标成 SEH）。
    f.cpu.esp() = top - 0x10u;
    f.mem.wr32(f.cpu.esp(), lift_fixture::kSentinel);
    LIFT_CHECK(f.guest_calls_.start(f.cpu, kCallee, {}, 4u, "test-old", noopContinuation, &err));
    LIFT_CHECK(f.guest_calls_.classifySyncSentinel(kSyncSentinel, entry) ==
               lift::SyncSentinelClass::None);
}

// =====================================================================================
// ⑩ M1：`pumpSyntheticEas` 的 pending / resolved / no-pop 纯决策接缝
// =====================================================================================
void casePumpRetentionDecision() {
    lift_test::g_current_case = "seh-boundary/pump-retention-decision";
    using lift::aot::SehPumpSettlement;
    using lift::aot::sehPumpSettlement;
    using lift::aot::sehPumpStartsEpisode;

    LIFT_CHECK(sehPumpStartsEpisode(true));   // 进入 SEH 泵 ⇒ episode pending
    LIFT_CHECK(!sehPumpStartsEpisode(false)); // 非 SEH 泵 ⇒ 不标

    // ★ 只有 Handled + 状态机真的闭合（busy_after=false）+ 不是 Stop 才 resolved。
    SehPumpSettlement s = sehPumpSettlement(true, false, false);
    LIFT_CHECK(s.mark_resolved);
    // ⛔ pop_retained 必须恒 false：把旧行为（busy 转 false 就 pop）改回来 ⇒ 这条红。
    LIFT_CHECK(!s.pop_retained);

    s = sehPumpSettlement(true, true, false);  // 还有 handler 帧 / 仍在 busy
    LIFT_CHECK(!s.mark_resolved);
    LIFT_CHECK(!s.pop_retained);

    s = sehPumpSettlement(false, false, true);  // Stop（未处理 / 非连续 / 跨宿主帧）
    LIFT_CHECK(!s.mark_resolved);
    LIFT_CHECK(!s.pop_retained);

    s = sehPumpSettlement(false, true, false);  // NotHandled 且仍 busy
    LIFT_CHECK(!s.mark_resolved);
    LIFT_CHECK(!s.pop_retained);

    s = sehPumpSettlement(false, false, false);  // NotHandled 且已不 busy
    LIFT_CHECK(!s.mark_resolved);
    LIFT_CHECK(!s.pop_retained);

    s = sehPumpSettlement(true, false, true);  // Stop 优先（即使 contradictory）
    LIFT_CHECK(!s.mark_resolved);
    LIFT_CHECK(!s.pop_retained);

    // 把决策接到 GuestCallStack 上：busy 转 false 只标 resolved、**不 pop**。
    Bare f;
    LIFT_CHECK(f.ok);
    if (!f.ok) return;
    const std::uint32_t top = f.layout.stack_top;
    const std::uint32_t slot = top - 0x40u;
    const std::uint32_t entry = top - 0x30u;
    f.mem.wr32(slot, kSyncSentinel);
    std::string err;
    LIFT_CHECK(f.guest_calls_.pushSyncFrame(f.cpu, "test-sync", slot, entry, kSyncSentinel, &err));
    err.clear();
    LIFT_CHECK(f.guest_calls_.retainSyncFramesForSeh(1u, &err));
    if (sehPumpStartsEpisode(true)) f.guest_calls_.noteSyncSehPending();
    const SehPumpSettlement settle = sehPumpSettlement(true, false, false);
    if (settle.mark_resolved) f.guest_calls_.noteSyncSehResolved();
    if (settle.pop_retained) (void)f.guest_calls_.popRetainedSehFrame(nullptr);
    // 旧实现在这里会 pop（depth 0）⇒ 保留帧在 SEH 收口后仍须活着（depth 1）。
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.guest_calls_.depth()), 1);
    LIFT_CHECK(f.guest_calls_.classifySyncSentinel(kSyncSentinel, entry) ==
               lift::SyncSentinelClass::PostSehResolved);
}

}  // namespace

int main() {
    caseSyncFrameRegistration();
    caseNestedLifo();
    caseResumeOnSyncIsLoud();
    caseThreeStates();
    caseStackTopDegenerate();
    casePopNonSyncIsLoud();
    // ★ sync-SEH（REQ-01M9V0ENYTWBNYF4HTQW875CNJ）
    caseRetainChainMixedReject();
    caseResetClearsChainState();
    caseSentinelClassification();
    casePumpRetentionDecision();
    return lift_test::finish("seh-boundary");
}
