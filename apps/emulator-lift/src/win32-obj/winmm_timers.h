// emulator-lift · winmm 多媒体定时器服务（设计 v2 §1.3 / §1.4 / §1.6 的可分离部分）
//
// ★ 这一层**不含 guest 语义**：它只有"表 + id 发号 + 到期判定 + 服务线程 + kill 同步 + 上界"。
//   `TimeProc` 怎么跑（第二 `X86` / 栈 / TEB / TLS / SEH）是 `WinmmRunner` 的事 —— 产品实现是
//   `AotWinmmRunner`（P3/P4），测试实现是 `FakeRunner`（P1）与 `ShimOnlyRunner`（P3）。
//
// ★ P1 的接线状态（⛔ 不要按"已经生效"读）：
//   `X86::winmm` 仍是 `nullptr`，`shims/kernel32_time.cpp` 仍走旧的协作式 `ShimState::timers`
//   ⇒ 服务**没有任何产品调用者**，只有 `tests/winmm_timer.cpp` / `tests/winmm_stop_bound.cpp`。
//   接服务是 P4（设计 §1.4）。⇒ 本文件的行为变化**不改变 AOT 的任何读数**。
//   ⚠ **P4 · C-1 起上面这段已过期**：AOT 产品臂已接（`AotHost` 把 `cpu_.winmm` 指向本服务）；
//     旧 vector 仍保留给 `Machine` 夹具。头注的完整重写在 P4 · C-3（设计 §2）。
//
// ★ 判据（红在哪；详见 tests/winmm_timer.cpp 文件头）：
//   · 一次到期 = 一个回调；one-shot 只在**回调返回后**删记录（同步 kill 才找得到它）；
//   · periodic 在 `cancel_requested` 时**不续约**；
//   · `TIME_KILL_SYNCHRONOUS` 的 kill 必须晚于回调返回；否则 kill 立即返回；
//   · kill 的上界 `Options::kill_wait_ms`（默认 = 设计值 5 s）超时 ⇒ 12 + `killTimeouts()`；
//   · `stop()` 的有界 join（默认 10 s）超时 ⇒ 诊断 + `std::_Exit(6)`。
//
// ★ 线程安全的形状（设计 §1.3 的硬约束）：
//   · 表 / 计数 / 状态只有一把 `std::mutex` + 一把 `std::condition_variable`；
//   · **调 `WinmmRunner` 的任何方法时都不持这把锁**（否则回调里 `setEvent` / `killEvent` 自锁）；
//   · 服务线程**一次只跑一个回调**（真 winmm 允许多个 timer 并发 —— 本作只有一个，登记在 §9 未做）。
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace lift {

class Clock;

// 一次到期的定时器（`WinmmRunner::run` 的入参）。字段名对齐 Win32 的 `timeSetEvent` 形参 +
// 设计 §1.3 的表项。`period_ms == 0 && oneshot == true` ⇒ 一次性。
struct WinmmTimerFire {
    std::uint32_t id = 0;             // 服务发的 id（= guest 看到的 uTimerID）
    std::uint32_t proc = 0;           // TimeProc 的 guest EA
    std::uint32_t user = 0;           // dwUser
    std::uint32_t resolution = 0;     // uResolution（只记录、不建模；设计 §1.3）
    std::uint32_t period_ms = 0;      // 0 = 一次性
    bool oneshot = true;
    bool kill_synchronous = false;    // 该 timer arm 时带了 TIME_KILL_SYNCHRONOUS
};

// 一次回调的派发统计（设计 §2.1 的合并口径）。
// ★ 口径：`lookupUncounted` **只**写 `lift_dyn_lookups` / `lift_dyn_misses`，不产生
//   `lookups/hits/misses`（§3.2 / §3.9 已核）。本阶段 `FakeRunner` 不填（保持 0）；
//   P3 的 `ShimOnlyRunner` / P4 的产品 runner 再按真实来源填。⛔ 不要假设五个字段同时有值。
struct WinmmRunStats {
    std::uint64_t lookups = 0;
    std::uint64_t hits = 0;
    std::uint64_t misses = 0;
    std::uint64_t lift_dyn_lookups = 0;
    std::uint64_t lift_dyn_misses = 0;
    std::uint64_t max_probes = 0;
};

// 在**服务线程**上跑一次 `TimeProc` 的接口（设计 §7.2）。
// ★ `prepare` 在**调用方线程**（P4 之后是持令牌的 shim 调用里）执行，且是幂等的：首次装配上下文 /
//   栈 / TEB / TLS，之后每轮只 `reset()`。
// ★ `run` 在服务线程执行；**不持** `WinmmTimerService` 的锁 ⇒ 回调里可以 reentrant 地
//   `setEvent` / `killEvent`。
class WinmmRunner {
public:
    virtual ~WinmmRunner() = default;
    virtual bool prepare(std::string* err) = 0;
    virtual bool run(const WinmmTimerFire& fire, WinmmRunStats* stats, std::string* err) = 0;
};

// 定时器服务（设计 §1.3 / §1.4 / §1.6）。
//
// 生命周期（AOT 装配的顺序，P4 落实）：
//   configure(runner, clock) → 每次 `run()`：reset() → 第一次 timeSetEvent 时 startIfNeeded()
//   → 收口 stop()。`~WinmmTimerService()` 也会 `stop()`（幂等），避免 `std::thread` 析构时
//   `joinable` ⇒ `std::terminate`。
class WinmmTimerService {
public:
    // 默认值 = 设计 v2 §2.4 / §1.6 的设计值；测试可注入小值（⛔ 不要让 CTest 真等 10 s）。
    struct Options {
        std::uint32_t kill_wait_ms = 5000;
        std::uint32_t stop_join_ms = 10000;
    };

    WinmmTimerService();
    explicit WinmmTimerService(Options options);
    ~WinmmTimerService();

    WinmmTimerService(const WinmmTimerService&) = delete;
    WinmmTimerService& operator=(const WinmmTimerService&) = delete;

    // 装配期：不给 runner / clock ⇒ 返回 false + `err`。⛔ 不在已启动之后重配。
    bool configure(WinmmRunner* runner, Clock* clock, std::string* err);

    // 每轮 `run()`：清表 / 计数 / 统计，并把服务恢复成"可再次启动"。
    // ★ 前一轮的线程必须已 join（本实现会先 `stop()`；那是幂等的）。
    void reset();

    // 登记一个定时器。返回 id（从 1 起，**成功才自增**）；失败（含启动被拒）⇒ 0，⛔ 不 hang。
    // ★ 参数校验的**逐字兼容面**在 shim（`kernel32_time.cpp`）里；这里只做 `proc==0 || delay==0`
    //   的防御。`event` 只看 `TIME_PERIODIC(0x1)` / `TIME_KILL_SYNCHRONOUS(0x100)`。
    std::uint32_t setEvent(std::uint32_t delay_ms, std::uint32_t resolution, std::uint32_t proc,
                           std::uint32_t user, std::uint32_t event);

    // 0 = 成功；11 = 未知 id；12 = 服务已停 / 失败 / 等回调超时（设计 §1.4 的文档化偏差）。
    // · Pending ⇒ 删 + 0；
    // · Running + 非 kill_synchronous ⇒ 置 `cancel_requested` 后立即 0（记录留到回调收尾删）；
    // · Running + kill_synchronous ⇒ 置位并等回调返回（上界 `Options::kill_wait_ms`）；
    // · 调用方就是服务线程自己 ⇒ 不等（自锁防护）。
    std::uint32_t killEvent(std::uint32_t id);

    // 首次 arm：在**调用方线程**里 `runner->prepare()`，成功后再起服务线程（幂等）。
    bool startIfNeeded(std::string* err);

    // 幂等：取消 pending、`notify_all`、等在飞回调、join；有界（`Options::stop_join_ms`）。
    // ★ 超时 ⇒ 完整诊断 + `std::_Exit(6)`（退出码 6 = winmm 停机超时，设计 §1.6）。
    // ★ P1 **不**在这里引入 `GuestToken::YieldGuard`：服务还不知道令牌（P4 在 AOT 层包 join）。
    void stop();

    std::uint64_t fires() const;         // **已完成**的回调次数
    std::uint32_t inflight() const;      // 正在跑的回调数（本实现 ∈ {0,1}；设计 §2.7 的 sample 读数）
    std::uint64_t killTimeouts() const;  // kill 返回 12 的次数（超时 / 已停 / 失败）
    std::uint64_t startRefusals() const; // `startIfNeeded` 失败被 `setEvent` 计入的次数
    // 本轮起过线程且尚未 `stop()` / `reset()`。★ 回调失败后线程会自行退出，但这里仍为 true
    // （`failed()` 才是失败面；`stop()` / `reset()` 之后为 false）。
    bool started() const;
    bool failed(std::string* why) const; // 回调报错 / runner 返回 false

    // ---- P4 取用面（C0-4）----
    // **本轮**（自上一次 `reset()` 以来）至少成功起过一次服务线程。
    // ★ 与 `started()` 的分工：`stop()` 会把 `started_` 清回 false，而本位**不清** —— 摘要 / 断言
    //   要分得清"本轮从未 arm"与"本轮 arm 过、已经停了"（`stop()` 之后到 `reset()` 之前仍为 true）。
    // ★ `reset()` **清**它：C-2 的 `winmm :` / `winmm-seh=` 是 **per-run** 门；不清就会把上一轮
    //   "起过服务线程"带进本轮没 arm 的摘要（而此时读数已 reset，语义不一致）。与 p4-design §1.7 一致。
    bool everStarted() const;
    // 无锁失败面（主循环块边界每块读一次；⛔ 不要在这里 `lock_guard(mu_)` —— 那是 C0-2）。
    bool failedFast() const { return failed_fast_.load(std::memory_order_relaxed); }
    // 派发统计的只读快照（收口摘要用；会锁 `mu_` 一次，⛔ 不在热路径调用）。
    WinmmRunStats dispatchTotals() const;

private:
    enum class State : std::uint8_t { Pending, Running };

    struct Entry {
        std::uint32_t id = 0;
        std::uint64_t due_100ns = 0;  // `Clock::now100ns()` 域（暂停对 guest 不可见）
        std::uint32_t period_ms = 0;  // 0 = 一次性
        std::uint32_t proc = 0;
        std::uint32_t user = 0;
        std::uint32_t resolution = 0;
        bool oneshot = true;
        bool kill_synchronous = false;
        State state = State::Pending;
        bool cancel_requested = false;
    };

    // 服务线程主体（一次一个回调；调 runner 前放锁）。
    void threadMain();

    // 下面三个只允许在持 `mu_` 时调用。
    Entry* findLocked(std::uint32_t id);
    void eraseLocked(std::uint32_t id);
    std::uint32_t waitRunningCallbackLocked(std::unique_lock<std::mutex>& lock, std::uint32_t id);
    void printStopTimeoutDiagLocked(std::uint32_t bound_ms);

    Options options_{};
    WinmmRunner* runner_ = nullptr;
    Clock* clock_ = nullptr;
    bool configured_ = false;
    bool started_ = false;
    bool stopping_ = false;
    bool failed_ = false;
    std::string failed_why_;
    // P4 取用面：失败面的**无锁**快照（与 `failed_` 同步置位、`reset()` 清）。
    // ★ 读侧只允许 relaxed：它只回答"要不要进冷路径"，不承担任何 happens-before。
    std::atomic<bool> failed_fast_{false};
    // `everStarted()` 的存储：**本轮**门（`reset()` 清、`stop()` 不清）。读侧无锁。
    std::atomic<bool> ever_started_{false};

    mutable std::mutex mu_;
    std::condition_variable cv_;
    std::thread thread_;
    std::thread::id service_thread_id_{};
    std::vector<Entry> timers_;
    std::uint32_t next_id_ = 1;
    std::uint64_t fires_ = 0;
    std::uint32_t inflight_ = 0;
    std::uint64_t kill_timeouts_ = 0;
    std::uint64_t start_refusals_ = 0;
    WinmmRunStats stats_{};
    bool thread_done_ = false;  // 服务线程已退出循环（`stop()` 的等待谓词）
};

}  // namespace lift
