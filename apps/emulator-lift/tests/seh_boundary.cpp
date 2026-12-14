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
    const std::uint32_t sentinel = kSyncSentinel;
    // `pushSyncFrame` **不写**内存（哨兵由发起方写：`lift_abi.cpp` 的 `callGuestSync`，IR 再写一遍同值）
    // ⇒ 夹具自己写，这正是"登记的槽值 == 现场值"的前提。
    f.mem.wr32(slot, sentinel);

    std::string err;
    LIFT_CHECK(f.guest_calls_.pushSyncFrame(f.cpu, "test-sync", slot, sentinel, &err));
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
    LIFT_CHECK(f.guest_calls_.pushSyncFrame(f.cpu, "test-sync", sync_slot, kSyncSentinel, &err));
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
    LIFT_CHECK(f.guest_calls_.pushSyncFrame(f.cpu, "test-sync", slot, kSyncSentinel, &err));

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
        LIFT_CHECK(f.guest_calls_.pushSyncFrame(f.cpu, "test-sync", slot, kSyncSentinel, &err));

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
    LIFT_CHECK(f.guest_calls_.pushSyncFrame(f.cpu, "test-above-stack", outside, kSyncSentinel, &err));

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
    LIFT_CHECK(f.guest_calls_.pushSyncFrame(f.cpu, "test-edge", inner, kSyncSentinel, &err));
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
    LIFT_CHECK(f.guest_calls_.pushSyncFrame(f.cpu, "test-sync", slot, kSyncSentinel, &err));
    LIFT_CHECK(err.empty());
    err.clear();
    LIFT_CHECK(f.guest_calls_.popSyncFrame(&err));
    LIFT_CHECK(err.empty());
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.guest_calls_.depth()), 0);
}

}  // namespace

int main() {
    caseSyncFrameRegistration();
    caseNestedLifo();
    caseResumeOnSyncIsLoud();
    caseThreeStates();
    caseStackTopDegenerate();
    casePopNonSyncIsLoud();
    return lift_test::finish("seh-boundary");
}
