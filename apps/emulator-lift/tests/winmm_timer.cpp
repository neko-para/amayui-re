// emulator-lift · `WinmmTimerService` 的 pure 守卫（设计 v2 §7.2 的 `winmm-timer-service`）
//
// 判据（红了意味着什么）：
//   ① oneshot：一个定时器**只**触发一次；`WinmmTimerFire` 的 id / proc / user 是登记时那一组，
//      回调返回后记录被删（再 kill 它 ⇒ 11）。
//   ② periodic-kill：周期项 ≥2 次后在 `Running` 中 kill ⇒ 返回 0 且**不续约**（之后 0 次）。
//   ③ kill-synchronous：带 `TIME_KILL_SYNCHRONOUS(0x100)` 的 kill **必须晚于**回调返回 ——
//      FakeRunner 的 enter / exit / kill-return 事件顺序是唯一判据（⛔ 不看墙钟）。
//   ④ kill-without-synchronous：不带的 kill 可以在回调返回**前**返回（顺序正好相反）。
//   ⑤ kill-timeout：回调永久阻塞 ⇒ kill 在 `kill_wait_ms` 上界处返回 12、`killTimeouts()==1`；
//      **并且** 真的等满了上界（`wait_for(0)` 那种"立即超时"要在这里红）。
//   ⑥ unknown-id：未知 id ⇒ 11（文档值 MMSYSERR_INVALPARAM）。
//   ⑦ callback-reentrant：回调里 `setEvent` / `killEvent` 不自锁，且服务在回调回来后照常工作。
//   ⑧ self-kill-synchronous：回调里 kill **自己**且带 `TIME_KILL_SYNCHRONOUS` ⇒ 走"调用方是服务线程
//      自己 ⇒ 不等"，返回 0 且不自锁（看门狗把死锁变成快红，⛔ 不是 CTest 超时）。
//   ⑨ lifecycle：未 configure ⇒ `setEvent` 返回 0；prepare 失败 ⇒ 0 + `startRefusals()`（⛔ 不 hang）；
//      `stop()` / `reset()` 幂等；`reset()` 清掉计数并允许下一轮重新起线程。
//   ⑩ route-shim（P4 · C-1）：**真实** `timeSetEvent` / `timeKillEvent` 在 `cpu.winmm != nullptr` 时
//      走服务分叉 —— 服务表收下（返回值 = 服务 id）、旧 `cpu.shim.timers` **恒空** 且
//      `next_timer_id` 不动；未 configure / prepare 失败 ⇒ 0；`cpu.winmm == nullptr` 的对照组
//      仍走旧 vector（`Machine` 路径逐字保留）。
//
// ★ 夹具 = `FakeRunner`（不执行 guest）：服务的合同**不需要**第二 `X86` / 栈 / TEB / TLS
//   （那些是 `winmm-second-context` 的判据，P3）。⇒ 顶层无条件注册 ⇒ pure 档。
// ★ 时间：用很短的 delay（5–10 ms）+ 条件变量等待；⛔ 不把"当前毫秒数"写成断言。
//   唯一的时间断言是 ⑤ 的**下界**（`kill_wait_ms - 余量`）—— 它只可能因为"没有等上界"而红。
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "check.h"
#include "fixture.h"
#include "runtime/clock.h"
#include "runtime/machine.h"
#include "runtime/shims.h"
#include "runtime/winmm_timers.h"
#include "shims/register.h"

namespace {

constexpr std::uint32_t kProcMain = 0x004D5E40u;
constexpr std::uint32_t kProcInner = 0x00401234u;
constexpr std::uint32_t kProcKeep = 0x00405678u;
constexpr std::uint32_t kUser = 0x0000C0FFu;
constexpr std::uint32_t kKillSync = 0x0100u;  // TIME_KILL_SYNCHRONOUS
constexpr std::uint32_t kPeriodic = 0x0001u;  // TIME_PERIODIC

void sleepMs(int ms) {
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

// 轮询一个谓词（超时返回最后一次取值）。★ 只用于"等一件事发生"，不参与任何时间判据。
bool waitFor(const std::function<bool()>& pred, int timeout_ms) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        if (pred()) return true;
        sleepMs(1);
    }
    return pred();
}

// 测试侧看门狗：一段路径在时限内没有 `disarm()` ⇒ `std::_Exit(7)`。
// ★ 只把"删掉上界 / 自锁"从 CTest 超时（mutate-check 记"不可判定"）变成**快红**；
//   ⛔ 不替代断言：成功路径必须在返回后立刻 `disarm()`。
class HangWatchdog {
public:
    HangWatchdog(int timeout_ms, const char* what)
        : what_(what), thread_([this, timeout_ms] {
              for (int waited = 0; waited < timeout_ms; waited += 5) {
                  if (disarmed_.load(std::memory_order_acquire)) return;
                  sleepMs(5);
              }
              if (disarmed_.load(std::memory_order_acquire)) return;
              std::fprintf(stderr,
                           "[winmm-timer-service] 看门狗：%s 超过 %d ms 未返回 ⇒ std::_Exit(7)\n",
                           what_, timeout_ms);
              std::fflush(stderr);
              std::_Exit(7);
          }) {}
    ~HangWatchdog() {
        disarm();
        if (thread_.joinable()) thread_.join();
    }
    void disarm() { disarmed_.store(true, std::memory_order_release); }

private:
    const char* what_;
    std::atomic<bool> disarmed_{false};
    std::thread thread_;
};

// 不执行 guest 的 runner：按脚本记录 run 的进入 / 退出，可故意阻塞（测 kill 上界 / 同步 kill）。
// ★ 事件日志的**顺序**是 ③④ 的唯一判据；测试线程也可以 `note()`（写 `kill-return`）。
class FakeRunner final : public lift::WinmmRunner {
public:
    bool prepare(std::string* err) override {
        std::lock_guard<std::mutex> lock(mu_);
        ++prepare_calls_;
        cv_.notify_all();
        if (!prepare_ok_) {
            if (err != nullptr) *err = "FakeRunner: prepare 被要求失败";
            return false;
        }
        return true;
    }

    bool run(const lift::WinmmTimerFire& fire, lift::WinmmRunStats* stats,
             std::string* err) override {
        (void)stats;  // P1 只断服务语义；派发统计的口径归 P3/P4（见 WinmmRunStats 头注）
        bool block = false;
        {
            std::lock_guard<std::mutex> lock(mu_);
            ++entered_;
            last_fire_ = fire;
            events_.push_back("enter");
            cv_.notify_all();
            block = block_forever_ || (block_at_ != 0 && entered_ == block_at_);
        }
        if (on_run_) on_run_(fire);
        if (block) {
            std::unique_lock<std::mutex> lock(mu_);
            cv_.wait(lock, [this] { return released_; });
        }
        {
            std::lock_guard<std::mutex> lock(mu_);
            events_.push_back("exit");
            cv_.notify_all();
        }
        if (!run_ok_) {
            if (err != nullptr) *err = "FakeRunner: run 被要求失败";
            return false;
        }
        return true;
    }

    bool waitEntered(std::uint64_t n, int timeout_ms) {
        std::unique_lock<std::mutex> lock(mu_);
        return cv_.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                            [this, n] { return entered_ >= n; });
    }
    void blockAt(std::uint64_t n) {
        std::lock_guard<std::mutex> lock(mu_);
        block_at_ = n;
    }
    void blockForever() {
        std::lock_guard<std::mutex> lock(mu_);
        block_forever_ = true;
    }
    void setPrepareOk(bool ok) {
        std::lock_guard<std::mutex> lock(mu_);
        prepare_ok_ = ok;
    }
    void setRunOk(bool ok) {
        std::lock_guard<std::mutex> lock(mu_);
        run_ok_ = ok;
    }
    void setOnRun(std::function<void(const lift::WinmmTimerFire&)> fn) {
        std::lock_guard<std::mutex> lock(mu_);
        on_run_ = std::move(fn);
    }
    void release() {
        std::lock_guard<std::mutex> lock(mu_);
        released_ = true;
        cv_.notify_all();  // 同一个 cv 同时服务 waitEntered / run 的阻塞
    }
    void note(const char* what) {
        std::lock_guard<std::mutex> lock(mu_);
        events_.push_back(what);
    }
    std::vector<std::string> events() const {
        std::lock_guard<std::mutex> lock(mu_);
        return events_;
    }
    lift::WinmmTimerFire lastFire() const {
        std::lock_guard<std::mutex> lock(mu_);
        return last_fire_;
    }
    std::uint64_t entered() const {
        std::lock_guard<std::mutex> lock(mu_);
        return entered_;
    }
    int prepareCalls() const {
        std::lock_guard<std::mutex> lock(mu_);
        return prepare_calls_;
    }

private:
    mutable std::mutex mu_;
    std::condition_variable cv_;
    std::vector<std::string> events_;
    lift::WinmmTimerFire last_fire_{};
    std::uint64_t entered_ = 0;
    int prepare_calls_ = 0;
    bool prepare_ok_ = true;
    bool run_ok_ = true;
    bool block_forever_ = false;
    std::uint64_t block_at_ = 0;
    bool released_ = false;
    std::function<void(const lift::WinmmTimerFire&)> on_run_;
};

// route-shim 的调用夹具：在一份**拷贝**的 `X86` 上铺一帧并调真实 shim（⛔ 不跑 guest）。
// ★ 用拷贝而不是 `m.cpu()`：既不污染 Machine 的主 cpu，也覆盖 `cpu.winmm` / `shim.timers` 的
//   分叉判据（两者都是 `X86` 的字段）。
std::uint32_t invokeTimeShim(lift::Machine& m, lift::X86& cpu, lift::ShimDef& def,
                             std::initializer_list<std::uint32_t> args) {
    cpu.esp() = m.layout().stack_top - 0x40u;
    m.mem().wr32(cpu.esp(), lift_fixture::kSentinel);
    std::uint32_t at = cpu.esp() + 4u;
    for (const std::uint32_t v : args) {
        m.mem().wr32(at, v);
        at += 4u;
    }
    cpu.eip = def.stub_ea;
    m.shims().invoke(cpu, def);
    return cpu.eax();
}

}  // namespace

int main() {
    using namespace lift_test;

    // ---- ① oneshot：只触发一次；参数是登记那一组；回调返回后记录已删 ----
    {
        g_current_case = "winmm-timer-service/oneshot";
        lift::Clock clock;
        FakeRunner runner;
        lift::WinmmTimerService svc({.kill_wait_ms = 2000, .stop_join_ms = 2000});
        std::string err;
        LIFT_CHECK(svc.configure(&runner, &clock, &err));
        LIFT_CHECK(!svc.started());
        const std::uint32_t id = svc.setEvent(5, 1, kProcMain, kUser, 0);
        LIFT_CHECK_NE_U32(id, 0u);
        LIFT_CHECK(svc.started());
        LIFT_CHECK(waitFor([&] { return svc.fires() >= 1; }, 2000));
        const lift::WinmmTimerFire fire = runner.lastFire();
        LIFT_CHECK_EQ_U32(fire.id, id);
        LIFT_CHECK_EQ_U32(fire.proc, kProcMain);
        LIFT_CHECK_EQ_U32(fire.user, kUser);
        LIFT_CHECK_EQ_U32(fire.resolution, 1u);
        LIFT_CHECK(fire.oneshot);
        LIFT_CHECK_EQ_U32(fire.period_ms, 0u);
        sleepMs(50);
        LIFT_CHECK(runner.entered() == 1u);  // 一次性 ⇒ 只跑 1 次
        LIFT_CHECK(svc.fires() == 1u);
        LIFT_CHECK_EQ_U32(runner.prepareCalls(), 1);  // startIfNeeded 幂等
        // 回调已返回 ⇒ 记录已删 ⇒ 再 kill 是"未知 id"
        LIFT_CHECK_EQ_U32(svc.killEvent(id), 11u);
        LIFT_CHECK(svc.killTimeouts() == 0u);
        svc.stop();
        LIFT_CHECK(!svc.started());
        svc.stop();  // 幂等
        LIFT_CHECK(!svc.started());
    }

    // ---- ② periodic-kill：≥2 次后 kill；在 Running 中 kill ⇒ 不续约 ----
    {
        g_current_case = "winmm-timer-service/periodic-kill";
        lift::Clock clock;
        FakeRunner runner;
        lift::WinmmTimerService svc({.kill_wait_ms = 2000, .stop_join_ms = 2000});
        std::string err;
        LIFT_CHECK(svc.configure(&runner, &clock, &err));
        runner.blockAt(2);  // 第 2 次回调里阻塞 ⇒ kill 落在 Running 状态
        const std::uint32_t id = svc.setEvent(5, 1, kProcMain, kUser, kPeriodic);
        LIFT_CHECK_NE_U32(id, 0u);
        LIFT_CHECK(runner.waitEntered(2, 2000));
        LIFT_CHECK_EQ_U32(svc.inflight(), 1u);
        LIFT_CHECK_EQ_U32(svc.killEvent(id), 0u);  // 非同步 ⇒ 立即返回 0
        runner.release();
        LIFT_CHECK(waitFor([&] { return svc.fires() >= 2; }, 2000));
        const std::uint64_t entered_after_kill = runner.entered();
        sleepMs(100);  // 周期 5 ms：若续约，这里会再触发十几次
        LIFT_CHECK(runner.entered() == entered_after_kill);
        LIFT_CHECK(entered_after_kill == 2u);
        LIFT_CHECK_EQ_U32(svc.inflight(), 0u);
        svc.stop();
    }

    // ---- ③ kill-synchronous：kill 必须晚于回调返回 ----
    {
        g_current_case = "winmm-timer-service/kill-synchronous";
        lift::Clock clock;
        FakeRunner runner;
        lift::WinmmTimerService svc({.kill_wait_ms = 2000, .stop_join_ms = 2000});
        std::string err;
        LIFT_CHECK(svc.configure(&runner, &clock, &err));
        runner.blockAt(1);
        const std::uint32_t id = svc.setEvent(5, 1, kProcMain, kUser, kKillSync);
        LIFT_CHECK_NE_U32(id, 0u);
        LIFT_CHECK(runner.waitEntered(1, 2000));
        std::atomic<bool> killer_entered{false};
        std::atomic<bool> killer_done{false};
        std::atomic<std::uint32_t> killer_rc{0xFFFFFFFFu};
        std::thread killer([&] {
            killer_entered = true;
            killer_rc = svc.killEvent(id);
            runner.note("kill-return");
            killer_done = true;
        });
        LIFT_CHECK(waitFor([&] { return killer_entered.load(); }, 2000));
        // 回调还阻塞着 ⇒ 同步 kill **不许**返回（300 ms 内）
        bool returned_early = false;
        for (int i = 0; i < 300 && !returned_early; ++i) {
            returned_early = killer_done.load();
            if (!returned_early) sleepMs(1);
        }
        LIFT_CHECK(!returned_early);
        runner.release();
        killer.join();
        LIFT_CHECK_EQ_U32(killer_rc.load(), 0u);
        const std::vector<std::string> events = runner.events();
        LIFT_CHECK(events.size() == 3u);
        if (events.size() == 3u) {
            LIFT_CHECK(events[0] == "enter");
            LIFT_CHECK(events[1] == "exit");
            LIFT_CHECK(events[2] == "kill-return");  // ★ 唯一判据：kill 晚于回调返回
        }
        LIFT_CHECK(waitFor([&] { return svc.fires() >= 1; }, 2000));
        svc.stop();
    }

    // ---- ④ kill-without-synchronous：kill 可以在回调返回前返回 ----
    {
        g_current_case = "winmm-timer-service/kill-without-synchronous";
        lift::Clock clock;
        FakeRunner runner;
        lift::WinmmTimerService svc({.kill_wait_ms = 2000, .stop_join_ms = 2000});
        std::string err;
        LIFT_CHECK(svc.configure(&runner, &clock, &err));
        runner.blockAt(1);
        const std::uint32_t id = svc.setEvent(5, 1, kProcMain, kUser, 0);  // 不带 0x100
        LIFT_CHECK_NE_U32(id, 0u);
        LIFT_CHECK(runner.waitEntered(1, 2000));
        std::atomic<bool> killer_done{false};
        std::atomic<std::uint32_t> killer_rc{0xFFFFFFFFu};
        std::thread killer([&] {
            killer_rc = svc.killEvent(id);
            runner.note("kill-return");
            killer_done = true;
        });
        // 回调仍阻塞 ⇒ 非同步 kill 必须已经返回
        LIFT_CHECK(waitFor([&] { return killer_done.load(); }, 2000));
        LIFT_CHECK_EQ_U32(killer_rc.load(), 0u);
        {
            const std::vector<std::string> events = runner.events();
            LIFT_CHECK(events.size() == 2u);
            if (events.size() == 2u) {
                LIFT_CHECK(events[0] == "enter");
                LIFT_CHECK(events[1] == "kill-return");  // kill 早于 "exit"（回调还没返回）
            }
        }
        runner.release();
        killer.join();
        LIFT_CHECK(waitFor([&] { return svc.fires() >= 1; }, 2000));
        const std::vector<std::string> after = runner.events();
        LIFT_CHECK(after.size() == 3u);
        if (after.size() == 3u) LIFT_CHECK(after[2] == "exit");
        svc.stop();
    }

    // ---- ⑤ kill-timeout：上界 kill_wait_ms 超时 ⇒ 12 + killTimeouts()==1（且真的等满了上界）----
    {
        g_current_case = "winmm-timer-service/kill-timeout";
        lift::Clock clock;
        FakeRunner runner;
        constexpr std::uint32_t kKillWaitMs = 50;
        lift::WinmmTimerService svc({.kill_wait_ms = kKillWaitMs, .stop_join_ms = 2000});
        std::string err;
        LIFT_CHECK(svc.configure(&runner, &clock, &err));
        runner.blockForever();
        const std::uint32_t id = svc.setEvent(5, 1, kProcMain, kUser, kKillSync);
        LIFT_CHECK_NE_U32(id, 0u);
        LIFT_CHECK(runner.waitEntered(1, 2000));
        LIFT_CHECK_EQ_U32(svc.inflight(), 1u);
        // ★ 看门狗：把 "wait_until 改成 wait()" 的变异从 CTest 超时变成 exit 7 的快红。
        HangWatchdog kill_watchdog(2000, "killEvent（同步等待）");
        const auto start = std::chrono::steady_clock::now();
        const std::uint32_t rc = svc.killEvent(id);
        kill_watchdog.disarm();
        const auto elapsed_ms = static_cast<std::int64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() -
                                                                 start)
                .count());
        LIFT_CHECK_EQ_U32(rc, 12u);
        LIFT_CHECK(svc.killTimeouts() == 1u);
        // ★ 下界：`wait_for(0)` / 不等上界的变异会在这里红（上界 50 ms，留 25 ms 余量给调度）。
        LIFT_CHECK(elapsed_ms >= static_cast<std::int64_t>(kKillWaitMs / 2));
        // ★ 上界：等太久 / 无界等待（被看门狗兜住的那类）也不会被当成"等满上界"。
        LIFT_CHECK(elapsed_ms <= static_cast<std::int64_t>(kKillWaitMs) + 1000);
        runner.release();
        LIFT_CHECK(waitFor([&] { return svc.fires() >= 1; }, 2000));
        LIFT_CHECK_EQ_U32(svc.inflight(), 0u);
        svc.stop();
    }

    // ---- ⑥ unknown-id：未知 id ⇒ 11 ----
    {
        g_current_case = "winmm-timer-service/unknown-id";
        lift::Clock clock;
        FakeRunner runner;
        lift::WinmmTimerService svc({.kill_wait_ms = 2000, .stop_join_ms = 2000});
        std::string err;
        LIFT_CHECK(svc.configure(&runner, &clock, &err));
        LIFT_CHECK_EQ_U32(svc.killEvent(0xDEADBEEFu), 11u);  // 表空（还没起线程）⇒ 11
        LIFT_CHECK(svc.killTimeouts() == 0u);
        const std::uint32_t id = svc.setEvent(5, 1, kProcMain, kUser, 0);
        LIFT_CHECK_NE_U32(id, 0u);
        LIFT_CHECK(waitFor([&] { return svc.fires() >= 1; }, 2000));
        LIFT_CHECK_EQ_U32(svc.killEvent(id), 11u);  // 一次性项已收尾
        LIFT_CHECK_EQ_U32(svc.killEvent(id + 1), 11u);
        svc.stop();
    }

    // ---- ⑦ callback-reentrant：回调里 setEvent / killEvent 不自锁，且之后服务照常工作 ----
    {
        g_current_case = "winmm-timer-service/callback-reentrant";
        lift::Clock clock;
        FakeRunner runner;
        lift::WinmmTimerService svc({.kill_wait_ms = 2000, .stop_join_ms = 2000});
        std::string err;
        LIFT_CHECK(svc.configure(&runner, &clock, &err));
        std::atomic<std::uint32_t> inner_pending{0};
        std::atomic<std::uint32_t> inner_kill{0xFFFFFFFFu};
        std::atomic<std::uint32_t> inner_keep{0};
        std::atomic<std::uint32_t> self_kill{0xFFFFFFFFu};
        runner.setOnRun([&](const lift::WinmmTimerFire& fire) {
            // ① 回调里登记一个 pending 项并立刻 kill 它（删表路径）；
            inner_pending = svc.setEvent(5, 1, kProcInner, 0x11u, 0);
            inner_kill = svc.killEvent(inner_pending.load());
            // ② 再登记一个留在表里的（服务回调返回后它必须照常触发）；
            inner_keep = svc.setEvent(5, 1, kProcKeep, 0x22u, 0);
            // ③ kill 自己（Running + 非同步 ⇒ 置 cancel_requested 后立即 0，不等待）。
            self_kill = svc.killEvent(fire.id);
        });
        const std::uint32_t id = svc.setEvent(5, 1, kProcMain, kUser, 0);
        LIFT_CHECK_NE_U32(id, 0u);
        LIFT_CHECK(waitFor([&] { return svc.fires() >= 2; }, 2000));
        LIFT_CHECK_NE_U32(inner_pending.load(), 0u);
        LIFT_CHECK_NE_U32(inner_keep.load(), 0u);
        LIFT_CHECK_NE_U32(inner_pending.load(), inner_keep.load());
        LIFT_CHECK_EQ_U32(inner_kill.load(), 0u);
        LIFT_CHECK_EQ_U32(self_kill.load(), 0u);
        LIFT_CHECK(runner.entered() == 2u);  // 自己 + 留下的那个（被 kill 的那个没跑）
        LIFT_CHECK_EQ_U32(runner.lastFire().proc, kProcKeep);
        svc.stop();
    }

    // ---- ⑧ self-kill-synchronous：回调里 kill 自己且带 TIME_KILL_SYNCHRONOUS ⇒ 不自锁、不等待 ----
    {
        g_current_case = "winmm-timer-service/self-kill-synchronous";
        lift::Clock clock;
        FakeRunner runner;
        lift::WinmmTimerService svc({.kill_wait_ms = 2000, .stop_join_ms = 2000});
        std::string err;
        LIFT_CHECK(svc.configure(&runner, &clock, &err));
        std::atomic<std::uint32_t> self_rc{0xFFFFFFFFu};
        runner.setOnRun([&](const lift::WinmmTimerFire& fire) {
            // Running + kill_synchronous + 调用方 == 服务线程自己 ⇒ 只能走"不等"分支。
            self_rc = svc.killEvent(fire.id);
        });
        // ★ 若 "服务线程自己 ⇒ 不等" 被删，这次 kill 会等自己的回调返回 ⇒ 自锁；
        //   看门狗把它变成 exit 7 而不是 CTest 超时。
        HangWatchdog watchdog(3000, "回调内同步 self-kill（应走“服务线程自己 ⇒ 不等”）");
        const std::uint32_t id = svc.setEvent(5, 1, kProcMain, kUser, kKillSync);
        LIFT_CHECK_NE_U32(id, 0u);
        LIFT_CHECK(waitFor([&] { return self_rc.load() != 0xFFFFFFFFu; }, 5000));
        watchdog.disarm();
        LIFT_CHECK_EQ_U32(self_rc.load(), 0u);
        LIFT_CHECK(waitFor([&] { return svc.fires() >= 1; }, 2000));
        sleepMs(50);
        LIFT_CHECK(svc.fires() == 1u);  // one-shot ⇒ 只一次
        LIFT_CHECK(runner.entered() == 1u);
        svc.stop();
    }

    // ---- ⑨ lifecycle：未 configure / prepare 失败 / stop / reset 幂等 ----
    {
        g_current_case = "winmm-timer-service/lifecycle";
        {
            lift::WinmmTimerService svc;  // 未 configure
            LIFT_CHECK_EQ_U32(svc.setEvent(5, 1, kProcMain, kUser, 0), 0u);
            LIFT_CHECK(!svc.started());
            svc.stop();  // 幂等
            svc.reset();  // 幂等
            LIFT_CHECK_EQ_U32(svc.setEvent(5, 1, kProcMain, kUser, 0), 0u);
        }
        lift::Clock clock;
        FakeRunner runner;
        lift::WinmmTimerService svc({.kill_wait_ms = 2000, .stop_join_ms = 2000});
        std::string err;
        LIFT_CHECK(svc.configure(&runner, &clock, &err));
        // prepare 失败 ⇒ setEvent 返回 0 + startRefusals()++（⛔ 不 hang）
        runner.setPrepareOk(false);
        LIFT_CHECK_EQ_U32(svc.setEvent(5, 1, kProcMain, kUser, 0), 0u);
        LIFT_CHECK(svc.startRefusals() == 1u);
        LIFT_CHECK(!svc.started());
        runner.setPrepareOk(true);
        const std::uint32_t id = svc.setEvent(5, 1, kProcMain, kUser, 0);
        LIFT_CHECK_NE_U32(id, 0u);
        LIFT_CHECK_EQ_U32(id, 1u);              // prepare 失败那次**没有**消耗 id
        LIFT_CHECK(svc.startRefusals() == 1u);  // 失败过一次，成功那次不再计
        LIFT_CHECK_EQ_U32(runner.prepareCalls(), 2);  // 失败一次 + 成功一次
        LIFT_CHECK(waitFor([&] { return svc.fires() >= 1; }, 2000));
        svc.stop();
        LIFT_CHECK(!svc.started());
        LIFT_CHECK_EQ_U32(svc.killEvent(id), 12u);  // 服务已停 ⇒ 12
        svc.stop();                                 // 幂等
        svc.stop();
        // reset：清表 / 计数，并允许下一轮重新起线程
        svc.reset();
        LIFT_CHECK(svc.fires() == 0u);
        LIFT_CHECK(svc.killTimeouts() == 0u);
        LIFT_CHECK(svc.startRefusals() == 0u);
        LIFT_CHECK(!svc.started());
        const std::uint32_t id2 = svc.setEvent(5, 1, kProcMain, kUser, 0);
        LIFT_CHECK_NE_U32(id2, 0u);
        LIFT_CHECK(id2 == 1u);  // reset 后 id 重新从 1 起（服务内发号）
        LIFT_CHECK(waitFor([&] { return svc.fires() >= 1; }, 2000));
        svc.stop();
        LIFT_CHECK(!svc.started());
    }

    // ---- ⑩ route-shim：真实 `timeSetEvent` / `timeKillEvent` 走 `cpu.winmm` 的服务分叉 ----
    {
        g_current_case = "winmm-timer-service/route-shim";
        lift_fixture::Fixture f;
        LIFT_CHECK(f.ok);
        if (!f.ok) return finish("winmm-timer-service");
        lift::Machine& m = f.m;
        // `initBare` 不跑 `prepare` ⇒ 自己注册（与 `tests/winmm_context.cpp` 同一口径）。
        lift::registerKernel32Shims(m.shims());
        lift::registerBootstrapShims(m.shims());
        LIFT_CHECK(f.use("winmm", "timeSetEvent") != 0);
        LIFT_CHECK(f.use("winmm", "timeKillEvent") != 0);
        lift::ShimDef* def_set = m.shims().findMutable("winmm", "timeSetEvent");
        lift::ShimDef* def_kill = m.shims().findMutable("winmm", "timeKillEvent");
        LIFT_CHECK(def_set != nullptr && def_kill != nullptr);
        if (def_set == nullptr || def_kill == nullptr) return finish("winmm-timer-service");

        lift::Clock clock;
        FakeRunner runner;
        lift::WinmmTimerService svc({.kill_wait_ms = 2000, .stop_join_ms = 2000});
        std::string err;
        LIFT_CHECK(svc.configure(&runner, &clock, &err));
        lift::X86 cpu = m.cpu();
        cpu.winmm = &svc;

        // ① 未 configure 的服务 ⇒ 0（分叉必须把失败折成 0，⛔ 不返回 id 让回调永远不跑）。
        {
            lift::WinmmTimerService unconfigured;
            lift::X86 c = cpu;
            c.winmm = &unconfigured;
            LIFT_CHECK_EQ_U32(invokeTimeShim(m, c, *def_set, {5, 1, kProcMain, kUser, 0}), 0u);
            LIFT_CHECK(!unconfigured.started());
        }
        // ② prepare 失败 ⇒ 0 + startRefusals（⛔ 不 hang；失败那次**不消耗** id）。
        runner.setPrepareOk(false);
        HangWatchdog prepare_watchdog(3000, "timeSetEvent（prepare 失败）");
        LIFT_CHECK_EQ_U32(invokeTimeShim(m, cpu, *def_set, {5, 1, kProcMain, kUser, 0}), 0u);
        prepare_watchdog.disarm();
        LIFT_CHECK(svc.startRefusals() == 1u);
        LIFT_CHECK(!svc.started());
        runner.setPrepareOk(true);

        // ③ 周期项：服务表收下 ⇒ 返回值是服务 id（从 1 起）；旧 vector 必须**不动**。
        const std::uint32_t periodic =
            invokeTimeShim(m, cpu, *def_set, {10000, 7, kProcMain, kUser, kPeriodic});
        LIFT_CHECK_NE_U32(periodic, 0u);
        LIFT_CHECK_EQ_U32(periodic, 1u);  // prepare 失败那次没有消耗 id（服务内发号）
        LIFT_CHECK(svc.started());
        LIFT_CHECK(cpu.shim.timers.empty());       // ★ route-shim 的核心判据
        LIFT_CHECK_EQ_U32(cpu.shim.next_timer_id, 1u);

        // ④ kill：同 id ⇒ 0；再 kill ⇒ 11；未知 ⇒ 11。
        LIFT_CHECK_EQ_U32(invokeTimeShim(m, cpu, *def_kill, {periodic}), 0u);
        LIFT_CHECK_EQ_U32(invokeTimeShim(m, cpu, *def_kill, {periodic}), 11u);
        LIFT_CHECK_EQ_U32(invokeTimeShim(m, cpu, *def_kill, {0xDEADBEEFu}), 11u);
        LIFT_CHECK(svc.killTimeouts() == 0u);

        // ⑤ 一次性项：到服务线程上触发一次 ⇒ FakeRunner 收到登记那一组参数。
        const std::uint32_t oneshot =
            invokeTimeShim(m, cpu, *def_set, {5, 3, kProcMain, kUser, 0});
        LIFT_CHECK_NE_U32(oneshot, 0u);
        LIFT_CHECK_EQ_U32(oneshot, 2u);
        LIFT_CHECK(waitFor([&] { return svc.fires() >= 1; }, 2000));
        const lift::WinmmTimerFire fire = runner.lastFire();
        LIFT_CHECK_EQ_U32(fire.id, oneshot);
        LIFT_CHECK_EQ_U32(fire.proc, kProcMain);
        LIFT_CHECK_EQ_U32(fire.user, kUser);
        LIFT_CHECK_EQ_U32(fire.resolution, 3u);
        LIFT_CHECK(fire.oneshot);
        LIFT_CHECK_EQ_U32(fire.period_ms, 0u);
        LIFT_CHECK_EQ_U32(invokeTimeShim(m, cpu, *def_kill, {oneshot}), 11u);  // 一次性项已收尾
        LIFT_CHECK(cpu.shim.timers.empty());
        LIFT_CHECK_EQ_U32(cpu.shim.next_timer_id, 1u);

        // ⑥ 对照组：`cpu.winmm == nullptr` ⇒ 旧协作式 vector（Machine 路径逐字保留）。
        lift::X86 legacy = m.cpu();
        legacy.winmm = nullptr;
        const std::uint32_t legacy_id =
            invokeTimeShim(m, legacy, *def_set, {5, 1, kProcMain, kUser, 0});
        LIFT_CHECK_NE_U32(legacy_id, 0u);
        LIFT_CHECK(legacy.shim.timers.size() == 1u);
        if (legacy.shim.timers.size() == 1u) {
            LIFT_CHECK_EQ_U32(legacy.shim.timers[0].id, legacy_id);
        }
        LIFT_CHECK_EQ_U32(legacy.shim.next_timer_id, legacy_id + 1u);
        LIFT_CHECK_EQ_U32(invokeTimeShim(m, legacy, *def_kill, {legacy_id}), 0u);
        LIFT_CHECK(legacy.shim.timers.empty());

        svc.stop();
        LIFT_CHECK(!svc.started());
    }

    return finish("winmm-timer-service");
}
