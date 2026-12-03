// emulator-lift · `Clock` 的 **seqlock 暂停快照**（winmm 设计 v2 §2.7；CTest: `clock-snapshot`）
//
// 红了意味着什么（判据）：
//   ① **冻结期间 guest 可见时间不前进**：`freeze()` 之后即使 raw 墙钟继续走，
//      `now100ns()` / `nowMs()` / `wall100ns()` 都停在冻结点（暂停期不能推进 guest 状态）；
//   ② **解冻后扣掉暂停**：`unfreeze()` 把整段冻结区间从读数里减掉 ⇒ 解冻后的 `now100ns()`
//      等于"没暂停"的时间线（暂停区间对 guest 逐位不可见）；
//   ③ **`pausedCommittedMs` 只含已结算区间**：冻结中它不变（同一暂停点连采两次逐位相同），
//      `pausedTotalMs` 才含当前冻结区间（控制层 sample 用前者、pause/resume 的 res 用后者）；
//   ④ **`hostPaused()` 与 `snap().frozen` 同源**：服务侧判据（暂停期不起新回调）读到的
//      就是 seqlock 快照里的那一位；
//   ⑤ **`setRawNowForTest` 归零暂停账与 `seq_`**：换读数来源后不带着上一次的冻结现场。
//
// ★ 档位 = pure（顶层无条件 `add_test`；零资产、毫秒级、不真睡）：本地用一个可写的"原始读数"
//   把时间做成确定性量（`setRawNowForTest`），并钉住墙钟 base（`setWallBaseForTest`）。
// ★ **变异 `clock-snapshot`**：删掉 `unfreeze()` 里 `paused_100ns_` 的累加 ⇒ ②③ 当场红
//   （解冻后 `now100ns()` 把整段暂停算进去；`pausedCommittedMs` 仍是 0）。
// ★ 只读 `Clock` 的公开读数，⛔ 不访问私有字段 / 不断言"某个纳秒数等于多少"之外的东西
//   （这里的数字是夹具注入的 raw 读数，不是对宿主时钟的断言）。
#include <cstdint>
#include <cstdio>

#include "check.h"
#include "runtime/clock.h"

namespace {

// 100 ns 单位下的夹具读数（`Clock::setRawNowForTest` 的来源）。
constexpr std::uint64_t kMs = 10000ull;              // 1 ms = 10,000 × 100 ns
constexpr std::uint64_t kSec = 1000ull * kMs;        // 1 s
constexpr std::uint64_t kWallBase = 1600000000ull * kSec;  // 2020-09-13 的 FILETIME 形状（只作偏移）

std::uint64_t g_raw = 0;
std::uint64_t rawNow() { return g_raw; }

// 每个用例一台新 Clock：注入 raw 读数 + 钉住墙钟 base（不依赖"当前年份"）。
void reset(lift::Clock& c, std::uint64_t raw) {
    g_raw = raw;
    c.setRawNowForTest(&rawNow);
    c.setWallBaseForTest(kWallBase);
}

// ① 冻结期间 `now100ns` / `nowMs` / `wall100ns` 不前进；committed 不变、total 涨。
void caseFrozenDoesNotAdvance() {
    lift_test::g_current_case = "clock-snapshot/frozen-does-not-advance";
    lift::Clock c;
    reset(c, kSec);  // raw = 1 s
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(c.now100ns()), static_cast<std::int64_t>(kSec));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(c.pausedCommittedMs()), 0);
    LIFT_CHECK(!c.frozen());
    LIFT_CHECK(!c.hostPaused());

    c.freeze();
    const lift::Clock::Snapshot s0 = c.snap();
    LIFT_CHECK(s0.frozen);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(s0.freeze_start_100ns),
                      static_cast<std::int64_t>(kSec));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(s0.paused_100ns), 0);

    g_raw += 300 * kMs;  // 真实时间走了 300 ms（暂停中）
    const std::uint64_t now_a = c.now100ns();
    const std::uint64_t now_b = c.now100ns();
    std::printf("clock-snapshot: freeze @ raw=1s, raw=1.3s ⇒ now=%llu / %llu（应立即相等且 = 1s）\n",
                static_cast<unsigned long long>(now_a), static_cast<unsigned long long>(now_b));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(now_a), static_cast<std::int64_t>(kSec));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(now_b), static_cast<std::int64_t>(kSec));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(c.nowMs()), 1000);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(c.wall100ns()),
                      static_cast<std::int64_t>(kWallBase + kSec));

    // ③ committed 只含已结算 ⇒ 冻结中恒 0；total 含当前冻结 ⇒ 300 ms。
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(c.pausedCommittedMs()), 0);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(c.pausedTotalMs()), 300);

    // ④ hostPaused / frozen / snap 一致。
    LIFT_CHECK(c.frozen());
    LIFT_CHECK(c.hostPaused());
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(c.snap().paused_100ns), 0);
}

// ② 解冻后扣掉暂停：guest 时间线 = "没暂停"；③ committed/total 都变成 300 ms。
void caseUnfreezeDeductsPause() {
    lift_test::g_current_case = "clock-snapshot/unfreeze-deducts-pause";
    lift::Clock c;
    reset(c, kSec);
    c.freeze();
    g_raw += 300 * kMs;
    c.unfreeze();

    LIFT_CHECK(!c.frozen());
    LIFT_CHECK(!c.hostPaused());
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(c.now100ns()), static_cast<std::int64_t>(kSec));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(c.pausedCommittedMs()), 300);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(c.pausedTotalMs()), 300);

    g_raw += 500 * kMs;  // 解冻后真实时间再走 500 ms
    std::printf("clock-snapshot: unfreeze @ raw=1.3s（暂停 300ms）⇒ raw=1.8s 时 now=%llu（应为 1.5s）\n",
                static_cast<unsigned long long>(c.now100ns()));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(c.now100ns()),
                      static_cast<std::int64_t>(kSec + 500 * kMs));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(c.nowMs()), 1500);
    // 暂停已结算 ⇒ committed 不随之后的 raw 走。
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(c.pausedCommittedMs()), 300);

    // 第二段暂停 200 ms ⇒ 累计 500 ms，时间戳仍后退不回去。
    c.freeze();
    g_raw += 200 * kMs;
    c.unfreeze();
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(c.pausedCommittedMs()), 500);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(c.pausedTotalMs()), 500);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(c.now100ns()),
                      static_cast<std::int64_t>(kSec + 500 * kMs));  // 两次暂停都不可见
}

// ⑤ 测试缝重置：注入新读数来源后不带旧冻结现场（`seq_` / paused / frozen / start 归零）。
void caseTestSeamResetsPause() {
    lift_test::g_current_case = "clock-snapshot/test-seam-resets-pause";
    lift::Clock c;
    reset(c, kSec);
    c.freeze();
    g_raw += 400 * kMs;
    c.unfreeze();  // paused = 400 ms

    const std::uint64_t kNewRaw = 7 * kSec;
    reset(c, kNewRaw);  // 重设原始读数来源（内部把暂停账 / seq 归零）
    LIFT_CHECK(!c.frozen());
    LIFT_CHECK(!c.hostPaused());
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(c.pausedCommittedMs()), 0);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(c.pausedTotalMs()), 0);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(c.now100ns()), static_cast<std::int64_t>(kNewRaw));
}

}  // namespace

int main() {
    caseFrozenDoesNotAdvance();
    caseUnfreezeDeductsPause();
    caseTestSeamResetsPause();
    return lift_test::finish("clock-snapshot");
}
