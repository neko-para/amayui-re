// emulator-lift · winmm 定时器服务实现（设计 v2 §1.3 / §1.4 / §1.6）
//
// ★ 锁纪律（本文件最重要的不变量）：
//   1. 表 / 状态 / 计数只由 `mu_` 保护；
//   2. **调 `runner_->prepare` / `runner_->run` 时都不持 `mu_`** —— 回调里会 reentrant 地
//      `timeSetEvent` / `timeKillEvent`（设计 §1.5 的 0x4D5EBC 防御分支），持锁就自锁；
//   3. `stop()` 等的是 `thread_done_`（服务线程退出循环），不是 `join()` 本身 —— 有界。
//
// ★ 与旧协作式路径（`ShimState::timers`）的关系：**没有**。本 TU 在 P1 不被任何产品代码引用
//   （`X86::winmm` 仍空）；接服务是 P4。⇒ 本实现再怎么写错，AOT 的读数也不会变。
#include "runtime/winmm_timers.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <utility>

#include "runtime/clock.h"

namespace lift {
namespace {

// Win32 `timeSetEvent` 的 `fuEvent` 位（与 `shims/kernel32_time.cpp` 的同名常量逐字一致）。
constexpr std::uint32_t kTimePeriodic = 0x0001u;
constexpr std::uint32_t kTimeKillSynchronous = 0x0100u;

// MMRESULT（`mmsyscom.h`）。
constexpr std::uint32_t kMmsyserrNoError = 0u;
constexpr std::uint32_t kMmsyserrInvalidParam = 11u;
constexpr std::uint32_t kMmsyserrError = 12u;

constexpr std::uint64_t k100nsPerMs = 10000ull;

const char* stateName(bool running) { return running ? "Running" : "Pending"; }

}  // namespace

WinmmTimerService::WinmmTimerService() = default;

WinmmTimerService::WinmmTimerService(Options options) : options_(options) {}

WinmmTimerService::~WinmmTimerService() { stop(); }

bool WinmmTimerService::configure(WinmmRunner* runner, Clock* clock, std::string* err) {
    if (runner == nullptr || clock == nullptr) {
        if (err != nullptr) *err = "winmm: configure 缺 WinmmRunner / Clock";
        return false;
    }
    std::lock_guard<std::mutex> lock(mu_);
    if (started_) {
        if (err != nullptr) *err = "winmm: configure 在服务线程已启动之后调用";
        return false;
    }
    if (thread_.joinable()) {
        if (err != nullptr) *err = "winmm: configure 时上一轮线程还没 join（先 reset()）";
        return false;
    }
    runner_ = runner;
    clock_ = clock;
    configured_ = true;
    return true;
}

void WinmmTimerService::reset() {
    stop();  // 幂等；上一轮线程若还活着，先按上界收掉它
    std::lock_guard<std::mutex> lock(mu_);
    timers_.clear();
    fires_ = 0;
    inflight_ = 0;
    kill_timeouts_ = 0;
    start_refusals_ = 0;
    stats_ = WinmmRunStats{};
    next_id_ = 1;
    stopping_ = false;
    failed_ = false;
    failed_why_.clear();
    // ★ 失败面的无锁快照必须与 `failed_` 一起清（否则第二轮 startIfNeeded 之前的块边界会读到
    //   上一轮的失败）。
    failed_fast_.store(false, std::memory_order_relaxed);
    // ★ B-2：`everStarted()` 是**本轮**门（C-2 的 per-run 摘要）⇒ 与其它计数一起清。
    //   `stop()` 仍不清它 —— "本轮 arm 过、已经停了"要为收口摘要保留。
    ever_started_.store(false, std::memory_order_relaxed);
    thread_done_ = false;
    service_thread_id_ = std::thread::id{};
}

bool WinmmTimerService::startIfNeeded(std::string* err) {
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (started_) return true;
        if (stopping_ || failed_) {
            if (err != nullptr) *err = "winmm: 服务已停 / 已失败（先 reset()）";
            return false;
        }
        if (!configured_ || runner_ == nullptr || clock_ == nullptr) {
            if (err != nullptr) *err = "winmm: 服务未 configure";
            return false;
        }
    }
    // ★ 在**调用方线程**、**不持锁**地装配上下文（设计 §1.4）：`prepare` 幂等，两个并发首 arm
    //   都调它也安全（第二个会看到 `started_` 并返回）。
    std::string prepare_err;
    if (!runner_->prepare(&prepare_err)) {
        if (err != nullptr) *err = prepare_err.empty() ? "winmm: runner.prepare 失败" : prepare_err;
        return false;
    }
    std::lock_guard<std::mutex> lock(mu_);
    if (started_) return true;
    if (stopping_ || failed_) {
        if (err != nullptr) *err = "winmm: 服务已停 / 已失败（prepare 之后）";
        return false;
    }
    if (thread_.joinable()) {
        if (err != nullptr) *err = "winmm: 上一轮线程还没 join（先 reset()）";
        return false;
    }
    try {
        thread_done_ = false;
        thread_ = std::thread([this] { threadMain(); });
    } catch (const std::exception& e) {
        if (err != nullptr) *err = std::string("winmm: 起服务线程失败：") + e.what();
        return false;
    }
    started_ = true;
    // ★ P4：本轮的"曾经起过"事实（`stop()` 不清、`reset()` 清）。与 `started_` 同处置位 ⇒
    //   不会出现"started_ 为真但 ever_started_ 为假"。
    ever_started_.store(true, std::memory_order_relaxed);
    return true;
}

std::uint32_t WinmmTimerService::setEvent(std::uint32_t delay_ms, std::uint32_t resolution,
                                          std::uint32_t proc, std::uint32_t user,
                                          std::uint32_t event) {
    // ★ 参数校验的逐字兼容面在 shim（`shims/kernel32_time.cpp`）；服务只做防御。
    if (proc == 0 || delay_ms == 0) {
        std::fprintf(stderr, "[winmm] timeSetEvent：lpTimeProc=%u / uDelay=%u 非法 ⇒ 返回 0\n",
                     proc, delay_ms);
        return 0;
    }
    std::string start_err;
    if (!startIfNeeded(&start_err)) {
        std::lock_guard<std::mutex> lock(mu_);
        ++start_refusals_;
        std::fprintf(stderr, "[winmm] timeSetEvent：服务启动被拒（%s）⇒ 返回 0\n",
                     start_err.c_str());
        return 0;
    }
    std::lock_guard<std::mutex> lock(mu_);
    if (stopping_ || failed_) {
        ++start_refusals_;
        std::fprintf(stderr, "[winmm] timeSetEvent：服务已停 / 已失败 ⇒ 返回 0\n");
        return 0;
    }
    Entry entry;
    entry.id = next_id_;
    entry.due_100ns = clock_->now100ns() + static_cast<std::uint64_t>(delay_ms) * k100nsPerMs;
    entry.period_ms = (event & kTimePeriodic) != 0 ? delay_ms : 0u;
    entry.proc = proc;
    entry.user = user;
    entry.resolution = resolution;
    entry.oneshot = (event & kTimePeriodic) == 0;
    entry.kill_synchronous = (event & kTimeKillSynchronous) != 0;
    entry.state = State::Pending;
    entry.cancel_requested = false;
    timers_.push_back(entry);
    const std::uint32_t id = next_id_;
    ++next_id_;  // ★ 成功才自增
    cv_.notify_all();
    return id;
}

std::uint32_t WinmmTimerService::killEvent(std::uint32_t id) {
    std::unique_lock<std::mutex> lock(mu_);
    if (!configured_) {
        ++kill_timeouts_;
        std::fprintf(stderr, "[winmm] timeKillEvent id=%u：服务未 configure ⇒ 12\n", id);
        return kMmsyserrError;
    }
    if (stopping_ || failed_) {
        ++kill_timeouts_;
        std::fprintf(stderr, "[winmm] timeKillEvent id=%u：服务已停 / 已失败 ⇒ 12\n", id);
        return kMmsyserrError;
    }
    Entry* entry = findLocked(id);
    if (entry == nullptr) return kMmsyserrInvalidParam;  // 未知 id ⇒ 11（文档值）
    if (entry->state == State::Pending) {
        eraseLocked(id);
        return kMmsyserrNoError;
    }
    // Running：先置取消位（回调收尾时据此**不续约**）。
    entry->cancel_requested = true;
    if (!entry->kill_synchronous) return kMmsyserrNoError;
    if (service_thread_id_ == std::this_thread::get_id()) return kMmsyserrNoError;  // 自己 ⇒ 不等
    return waitRunningCallbackLocked(lock, id);
}

std::uint32_t WinmmTimerService::waitRunningCallbackLocked(std::unique_lock<std::mutex>& lock,
                                                           std::uint32_t id) {
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(options_.kill_wait_ms);
    for (;;) {
        if (failed_ || stopping_) {
            ++kill_timeouts_;
            std::fprintf(stderr, "[winmm] timeKillEvent id=%u：等服务收尾时已停 / 已失败 ⇒ 12\n", id);
            return kMmsyserrError;
        }
        if (findLocked(id) == nullptr) return kMmsyserrNoError;  // 回调已收尾、记录已删
        if (cv_.wait_until(lock, deadline) == std::cv_status::timeout) {
            if (findLocked(id) == nullptr) return kMmsyserrNoError;  // 恰好在到期点收尾
            ++kill_timeouts_;
            std::fprintf(stderr,
                         "[winmm] timeKillEvent id=%u：等回调返回超时（%u ms，设计上界 5000）⇒ 12\n",
                         id, options_.kill_wait_ms);
            return kMmsyserrError;
        }
    }
}

void WinmmTimerService::stop() {
    std::unique_lock<std::mutex> lock(mu_);
    if (service_thread_id_ == std::this_thread::get_id()) {
        // 防御：服务线程自己调 stop 不能 join 自己（正常路径不会走到；收尾留给下一次 stop()）。
        stopping_ = true;
        timers_.clear();
        cv_.notify_all();
        return;
    }
    if (!thread_.joinable()) {
        timers_.clear();
        inflight_ = 0;
        stopping_ = true;
        return;
    }
    stopping_ = true;
    // 取消所有 pending（Running 的那一个要等它自己返回；`cancel_requested` 不在这里动）。
    timers_.erase(std::remove_if(timers_.begin(), timers_.end(),
                                 [](const Entry& e) { return e.state == State::Pending; }),
                  timers_.end());
    cv_.notify_all();
    const std::uint32_t bound_ms = options_.stop_join_ms;
    if (!cv_.wait_for(lock, std::chrono::milliseconds(bound_ms),
                      [this] { return thread_done_; })) {
        printStopTimeoutDiagLocked(bound_ms);
        std::_Exit(6);  // 设计 §1.6：6 = winmm 停机超时
    }
    timers_.clear();
    lock.unlock();
    thread_.join();
    lock.lock();
    started_ = false;
    thread_done_ = false;
    service_thread_id_ = std::thread::id{};
}

void WinmmTimerService::threadMain() {
    std::unique_lock<std::mutex> lock(mu_);
    service_thread_id_ = std::this_thread::get_id();
    while (!stopping_) {
        // 暂停期：guest 看不见时间前进 ⇒ 不判到期，1 ms 轮询等恢复（设计 §1.3）。
        if (clock_->frozen()) {
            cv_.wait_for(lock, std::chrono::milliseconds(1));
            continue;
        }
        const std::uint64_t now = clock_->now100ns();
        Entry* due = nullptr;
        for (Entry& entry : timers_) {
            if (entry.state != State::Pending) continue;
            if (due == nullptr || entry.due_100ns < due->due_100ns) due = &entry;
        }
        if (due == nullptr) {
            cv_.wait_for(lock, std::chrono::milliseconds(20));  // 空表：等 setEvent / stop
            continue;
        }
        if (due->due_100ns > now) {
            std::uint64_t wait_ms = (due->due_100ns - now + k100nsPerMs - 1) / k100nsPerMs;
            if (wait_ms == 0) wait_ms = 1;
            if (wait_ms > 20) wait_ms = 20;  // 上限：frozen / stop 的变化最多 20 ms 内被看到
            cv_.wait_for(lock, std::chrono::milliseconds(wait_ms));
            continue;
        }
        // 到期：标 Running（**保留记录**，同步 kill 靠它找到），拷出 fire，然后**放锁**调 runner。
        const std::uint32_t id = due->id;
        due->state = State::Running;
        inflight_ = 1;
        WinmmTimerFire fire;
        fire.id = due->id;
        fire.proc = due->proc;
        fire.user = due->user;
        fire.resolution = due->resolution;
        fire.period_ms = due->period_ms;
        fire.oneshot = due->oneshot;
        fire.kill_synchronous = due->kill_synchronous;
        lock.unlock();
        WinmmRunStats stats{};
        std::string run_err;
        const bool ok = runner_->run(fire, &stats, &run_err);
        lock.lock();
        inflight_ = 0;
        ++fires_;
        stats_.lookups += stats.lookups;
        stats_.hits += stats.hits;
        stats_.misses += stats.misses;
        stats_.lift_dyn_lookups += stats.lift_dyn_lookups;
        stats_.lift_dyn_misses += stats.lift_dyn_misses;
        if (stats.max_probes > stats_.max_probes) stats_.max_probes = stats.max_probes;
        Entry* entry = findLocked(id);
        if (!ok) {
            failed_ = true;
            // ★ P4 · C0-2：无锁失败面与锁内的 `failed_` 同处置位（块边界只读这个原子）。
            failed_fast_.store(true, std::memory_order_relaxed);
            failed_why_ = run_err.empty() ? "winmm: runner.run 返回失败" : run_err;
            if (entry != nullptr) eraseLocked(id);
            stopping_ = true;  // 线程收工；`failed()` 由 AOT 在块边界读（P4）
        } else if (entry != nullptr) {
            if (entry->cancel_requested || entry->oneshot) {
                // ★ 回调返回后**才**删（one-shot 不能在触发前 erase，否则同步 kill 找不到）。
                eraseLocked(id);
            } else {
                entry->due_100ns += static_cast<std::uint64_t>(entry->period_ms) * k100nsPerMs;
                entry->state = State::Pending;
            }
        }
        cv_.notify_all();
    }
    thread_done_ = true;
    cv_.notify_all();
}

void WinmmTimerService::printStopTimeoutDiagLocked(std::uint32_t bound_ms) {
    std::fprintf(stderr,
                 "[winmm] stop() 超时（上界 %u ms）：inflight=%u fires=%llu 表项=%zu\n", bound_ms,
                 inflight_, static_cast<unsigned long long>(fires_), timers_.size());
    for (const Entry& entry : timers_) {
        std::fprintf(stderr,
                     "  timer id=%u state=%s proc=0x%08X due=%llu period=%u kill_sync=%d "
                     "cancel=%d\n",
                     entry.id, stateName(entry.state == State::Running),
                     static_cast<unsigned>(entry.proc),
                     static_cast<unsigned long long>(entry.due_100ns), entry.period_ms,
                     entry.kill_synchronous ? 1 : 0, entry.cancel_requested ? 1 : 0);
    }
    std::fprintf(stderr, "  ⇒ std::_Exit(6)（winmm 停机超时；设计 v2 §1.6 / §2.4）\n");
    std::fflush(stderr);
}

WinmmTimerService::Entry* WinmmTimerService::findLocked(std::uint32_t id) {
    for (Entry& entry : timers_) {
        if (entry.id == id) return &entry;
    }
    return nullptr;
}

void WinmmTimerService::eraseLocked(std::uint32_t id) {
    for (std::size_t i = 0; i < timers_.size(); ++i) {
        if (timers_[i].id != id) continue;
        timers_.erase(timers_.begin() + static_cast<std::ptrdiff_t>(i));
        return;
    }
}

std::uint64_t WinmmTimerService::fires() const {
    std::lock_guard<std::mutex> lock(mu_);
    return fires_;
}

std::uint32_t WinmmTimerService::inflight() const {
    std::lock_guard<std::mutex> lock(mu_);
    return inflight_;
}

std::uint64_t WinmmTimerService::killTimeouts() const {
    std::lock_guard<std::mutex> lock(mu_);
    return kill_timeouts_;
}

std::uint64_t WinmmTimerService::startRefusals() const {
    std::lock_guard<std::mutex> lock(mu_);
    return start_refusals_;
}

bool WinmmTimerService::started() const {
    std::lock_guard<std::mutex> lock(mu_);
    return started_;
}

bool WinmmTimerService::failed(std::string* why) const {
    std::lock_guard<std::mutex> lock(mu_);
    if (failed_ && why != nullptr) *why = failed_why_;
    return failed_;
}

bool WinmmTimerService::everStarted() const {
    return ever_started_.load(std::memory_order_relaxed);
}

WinmmRunStats WinmmTimerService::dispatchTotals() const {
    std::lock_guard<std::mutex> lock(mu_);
    return stats_;
}

}  // namespace lift
