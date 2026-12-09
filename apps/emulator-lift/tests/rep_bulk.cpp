// emulator-lift · `rep movs*` / `rep stos*` 的**闸门**（`repBulkPlan` 的纯判定；pure 档）
//
// 规格：REQ-01M75XK0XRTSWCZ4G8A5W2GW8（已裁决：做；落点 `exec_string.cpp`；开关在 `X86` 上）。
//
// ★ P0b §5 缩水（2026-12-10）——**保 CTest 名 `rep-bulk`、保 case 名与锚 `#gate/direction-overlap`**：
//   原测试是"两臂差分"（`X86::rep_bulk = true/false` 各起一台 `Machine`，跑同一份合成机器码，
//   逐字节 / 逐寄存器 / 诊断面 / 命中计数全比）。解释器退役后**没有**那个执行面 ⇒ 删掉：
//     · `runDifferential()`（全矩阵两臂差分）与 `X86::rep_bulk` 开关的用法
//       （产品开关已在批次 4 的 C2 删除 —— `exec_string.cpp` 的快路径现在恒开）；
//     · `runEcxZeroUncommitted()`（`ECX == 0` × 未提交页的"不 fault / 寄存器不动"——那是 run loop 的产物）。
//   **执行面**交给 AOT 的真实 run：`@lift_rep_bulk` 走的就是同一个 `repBulkPlan` /
//   `repBulkExecute`（`src/gen/lift_gen_emit.cpp:5881-5897`、`aot/rep_bulk.h:74-80`；
//   解释器那条同名路径已随批次 4 删除）。
//   ⛔ 闸门的 5 组判定（`Ok / NotApplicable / CrossBoundary / Uncommitted / ReverseOverlap`）
//   **一条没删** —— 这正是本文件今天唯一能独立证明的东西。
//
// 为什么闸门的两条（跨 4 GiB / safe-mode committed）必须直接断言判定、而不是跑机器码：
//   放它们过去时逐元素臂会 fault 或读出界，"证明闸门在"的夹具自己先崩。方向 × 重叠那一条
//   本来由差分抓；现在它由 `gate/direction-overlap`（锚）的判定直接钉住。
//
// ★ 夹具：`tests/fake_x86.h` 的 `BareFixture`（`cpu / mem / layout`）——
//   本文件只借 `X86::ecx/esi/edi/setDf` 与 `repBulkPlan`，**不执行任何 guest 指令**。
#include <cstdint>
#include <cstdio>

#include "check.h"
#include "fake_x86.h"
#include "aot/rep_bulk.h"

namespace {

using lift::Insn;
using lift::Op;
using lift::RepBulkWhy;

constexpr std::uint32_t kBufEa = 0x00480000u;   // 数据缓冲（64 KiB，全部已提交）
constexpr std::uint32_t kBufSize = 0x10000u;
// ★ "4 GiB 预留里**没提交**的一段"：取 arena 的**上界**（`GuestLayout` 是布局唯一真源）。
//   ⛔ 不要写 `0x30000000` —— 那是 128 MiB 时代的 arena 上界；容量抬到 256 MiB 后它**已被 arena 整段提交**
//   （`SurfaceArena::init` ⇒ `GuestHeap::init` 一次 commit），"未提交"这个前提当场失效（本用例因此红过）。
//   取 arena 上界还保证 `kUncommittedEa - 0x1000` 仍落在已提交的 arena 里（"未提交页在跨度中间"那条用例）。
constexpr std::uint32_t kUncommittedEa = lift::GuestLayout{}.arena_base + lift::GuestLayout{}.arena_size;

// 闸门的唯一入口：铺 `ECX/ESI/EDI/DF`（`repBulkPlan` 只读这四格 + `Insn` 的 op/opsz/rep）。
RepBulkWhy gateOf(lift_fixture::Bare& g, Op op, std::uint32_t ecx, std::uint32_t esi, std::uint32_t edi,
                  std::uint8_t size, int rep, bool df, std::uint64_t* bytes = nullptr,
                  bool* overlap = nullptr) {
    Insn in;
    in.op = op;
    in.opsz = size;
    in.rep = static_cast<std::uint8_t>(rep);
    g.cpu.ecx() = ecx;
    g.cpu.esi() = esi;
    g.cpu.edi() = edi;
    g.cpu.setDf(df);
    const lift::RepBulkPlan p = lift::repBulkPlan(g.cpu, in, size);
    if (bytes) *bytes = p.bytes;
    if (overlap) *overlap = p.overlap;
    return p.why;
}

void runGates() {
    lift_fixture::Bare g;
    if (!g.ok) {
        LIFT_CHECK(g.ok);
        return;
    }
    // ★ 前提（复审 F1）：`gate/committed` 的"未提交页"取的是 **arena 上界** ⇒ 必须先把 arena
    //   整段提交。旧的 `Machine::initBare` 里 `SurfaceArena::init`（⇒ `GuestHeap::init` 一次 commit）
    //   就是这一步；`Bare::init()` 只 commit 主栈，arena 是 **opt-in**（`initSurfaces()`）。
    //   ⛔ 不提交的话 `kUncommittedEa - 0x1000` 也仍未提交 ⇒ "未提交页落在跨度中间"那条退化成恒真。
    LIFT_CHECK(g.initSurfaces());
    LIFT_CHECK(g.mem.committed(kUncommittedEa - 0x1000u, 0x1000u));
    // 把数据缓冲**提交**上：`gate/committed` 那条要能区分"已提交 ⇒ 放行"与"未提交 ⇒ 退回"
    // （否则"safe mode 下永远退回"也能让判据恒真）。
    LIFT_CHECK(g.mem.commit(kBufEa, kBufSize, lift::RegionKind::Image, "rep-bulk-gate"));

    lift_test::g_current_case = "gate/mul-64bit";
    {
        // ★ `ECX=0x40000001, size=4 ⇒ n = 0x1_00000004`。**32 位**算会得 4（闸门失效）⇒ 这条钉住
        //    "`ECX × 元素宽度` 用 64 位算"。
        std::uint64_t bytes = 0;
        LIFT_CHECK(gateOf(g, Op::Movs, 0x40000001u, kBufEa, kBufEa, 4, 0xF3, false, &bytes) ==
                    RepBulkWhy::CrossBoundary);
        LIFT_CHECK(bytes == 0x100000004ull);
        // n 恰好 = 4 GiB：也不许快路径（宿主平坦映射只有 4 GiB）
        LIFT_CHECK(gateOf(g, Op::Movs, 0x40000000u, kBufEa, kBufEa, 4, 0xF3, false) ==
                   RepBulkWhy::CrossBoundary);
        // ★ `start == 0, n == 4 GiB`：区间 `[0, 4 GiB)` 在地址空间上是"合法"的 ⇒ 只有 `n < 4 GiB`
        //   这一条能挡住它；漏掉就会被截断成 `n = 0`（"什么都不搬、ECX 却清零"）。
        LIFT_CHECK(gateOf(g, Op::Stos, 0x40000000u, 0, 0u, 4, 0xF3, false) == RepBulkWhy::CrossBoundary);
        // `ECX=0x10000001, size=1`：n 本身 < 4 GiB，但 dst + n 跨界 ⇒ 退回
        LIFT_CHECK(gateOf(g, Op::Stos, 0x10000001u, 0, 0xFF000000u, 1, 0xF3, false) ==
                   RepBulkWhy::CrossBoundary);
        // 目标上界：dst + n > 4 GiB
        LIFT_CHECK(gateOf(g, Op::Stos, 0x100u, 0, 0xFFFFFF00u, 4, 0xF3, false) == RepBulkWhy::CrossBoundary);
        // 源上界：src + n > 4 GiB
        LIFT_CHECK(gateOf(g, Op::Movs, 0x10u, 0xFFFFFFF0u, kBufEa, 4, 0xF3, false) == RepBulkWhy::CrossBoundary);
        // 边界**含**：dst + n == 4 GiB 是合法的（最后一个字节在 4 GiB-1）
        LIFT_CHECK(gateOf(g, Op::Stos, 0x400u, 0, 0xFFFFF000u, 4, 0xF3, false) == RepBulkWhy::Ok);
    }

    lift_test::g_current_case = "gate/ecx-zero";
    {
        std::uint64_t bytes = 123;
        LIFT_CHECK(gateOf(g, Op::Movs, 0u, kBufEa, kBufEa, 4, 0xF3, false, &bytes) == RepBulkWhy::NotApplicable);
        LIFT_CHECK(bytes == 0ull);
        LIFT_CHECK(gateOf(g, Op::Stos, 0u, 0, kBufEa, 1, 0xF3, false) == RepBulkWhy::NotApplicable);
    }

    lift_test::g_current_case = "gate/committed";
    {
        // ★ safe mode + 未提交页 ⇒ 必须退回（写之前判：替 guest 搬等于把 fault 掩盖成"部分拷贝"）
        g.mem.setSafeMode(true);
        LIFT_CHECK(gateOf(g, Op::Stos, 64u, 0, kUncommittedEa, 4, 0xF3, false) == RepBulkWhy::Uncommitted);
        LIFT_CHECK(gateOf(g, Op::Movs, 64u, kUncommittedEa, kBufEa, 4, 0xF3, false) == RepBulkWhy::Uncommitted);
        // 未提交页落在跨度**中间**（不是首字节）：同样必须退回
        // （前提 = 跨度第一页已提交：由 `runGates()` 开头的 `initSurfaces()` + `committed(...)` 固化）
        LIFT_CHECK(gateOf(g, Op::Stos, 0x2000u, 0, kUncommittedEa - 0x1000u, 4, 0xF3, false) ==
                   RepBulkWhy::Uncommitted);
        // 已提交（缓冲区内）：放行 —— 否则上面三条可能只是"safe mode 下永远退回"的恒真判据
        LIFT_CHECK(gateOf(g, Op::Stos, 64u, 0, kBufEa, 4, 0xF3, false) == RepBulkWhy::Ok);
        g.mem.setSafeMode(false);
        // ⚠ 与 guest `_memcpy` 同口径：非 safe mode 下**不查** committed（同一地址 ⇒ 放行）
        LIFT_CHECK(gateOf(g, Op::Stos, 64u, 0, kUncommittedEa, 4, 0xF3, false) == RepBulkWhy::Ok);
    }

    lift_test::g_current_case = "gate/direction-overlap";
    {
        bool ov = false;
        // DF=0 + dst<src（重叠，位移 1）：可前向块搬
        LIFT_CHECK(gateOf(g, Op::Movs, 8u, kBufEa + 1u, kBufEa, 4, 0xF3, false, nullptr, &ov) == RepBulkWhy::Ok);
        LIFT_CHECK(ov);
        // DF=0 + dst>src（重叠）：逆向涂抹 ⇒ 退回
        LIFT_CHECK(gateOf(g, Op::Movs, 8u, kBufEa, kBufEa + 1u, 4, 0xF3, false) == RepBulkWhy::ReverseOverlap);
        // DF=1 + dst>src（重叠）：可后向块搬
        LIFT_CHECK(gateOf(g, Op::Movs, 8u, kBufEa, kBufEa + 1u, 4, 0xF3, true) == RepBulkWhy::Ok);
        // DF=1 + dst<src（重叠）：逆向涂抹 ⇒ 退回
        LIFT_CHECK(gateOf(g, Op::Movs, 8u, kBufEa + 1u, kBufEa, 4, 0xF3, true) == RepBulkWhy::ReverseOverlap);
        // dst == src：内存不变，两个方向都放行
        LIFT_CHECK(gateOf(g, Op::Movs, 8u, kBufEa, kBufEa, 4, 0xF3, false) == RepBulkWhy::Ok);
        LIFT_CHECK(gateOf(g, Op::Movs, 8u, kBufEa, kBufEa, 4, 0xF3, true) == RepBulkWhy::Ok);
        // 不重叠：方向无关（`dst>src` 也不该被拦 —— 拦了只是慢，但那是恒真的"永远退回"）
        LIFT_CHECK(gateOf(g, Op::Movs, 8u, kBufEa, kBufEa + 0x8000u, 4, 0xF3, false) == RepBulkWhy::Ok);
        LIFT_CHECK(gateOf(g, Op::Movs, 8u, kBufEa + 0x8000u, kBufEa, 4, 0xF3, true) == RepBulkWhy::Ok);
        // `stos` 没有源 ⇒ 方向闸门与它无关
        LIFT_CHECK(gateOf(g, Op::Stos, 8u, 0, kBufEa + 1u, 4, 0xF3, true) == RepBulkWhy::Ok);
    }

    lift_test::g_current_case = "gate/shape";
    {
        // 形态：不是 rep / 不是 movs·stos / 宽度非法 ⇒ 都不算"被闸门拦下"
        LIFT_CHECK(gateOf(g, Op::Movs, 8u, kBufEa, kBufEa, 4, 0x00, false) == RepBulkWhy::NotApplicable);
        LIFT_CHECK(gateOf(g, Op::Lods, 8u, kBufEa, 0, 4, 0xF3, false) == RepBulkWhy::NotApplicable);
        LIFT_CHECK(gateOf(g, Op::Scas, 8u, 0, kBufEa, 4, 0xF2, false) == RepBulkWhy::NotApplicable);
        LIFT_CHECK(gateOf(g, Op::Stos, 8u, 0, kBufEa, 3, 0xF3, false) == RepBulkWhy::NotApplicable);
        // 正面控制：同一组参数在合法宽度下必须放行（否则上面三条只是"永远 NotApplicable"）
        LIFT_CHECK(gateOf(g, Op::Stos, 8u, 0, kBufEa, 4, 0xF3, false) == RepBulkWhy::Ok);
    }
}

}  // namespace

int main() {
    using namespace lift_test;

    runGates();

    // 汇总（`finish` 在 0 条断言时也返回非 0：空夹具不算绿）
    std::printf("rep-bulk: gate-only (5 组纯判定；两臂差分/rep_bulk 开关已随解释器退役)\n");
    return finish("rep-bulk");
}
