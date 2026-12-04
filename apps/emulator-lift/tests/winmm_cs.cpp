// emulator-lift · `winmm-cs-block`（P3 · C-2 的守卫；pure 档）
//
// 判据（红了意味着什么）：
//   ① 主线程先 `EnterCriticalSection`，winmm 上下文的宿主 worker 线程再 `Enter` 时**必须真的阻塞**：
//      主线程持锁期间 worker 不返回；主线程 `Leave` 之后 worker 才拿到锁（顺序用
//      `std::condition_variable` 断言，⛔ 不用 sleep 当判据）。
//   ② guest `CRITICAL_SECTION` 的账本跨线程正确：`OwningThread` = 当前持有者的 guest thread id、
//      `RecursionCount` 1 → 0 → 1；主/worker 的 `thread_id` 不同。
//   ③ `guestToken().violations() == 0` / `maxConcurrent() <= 1`。
//
// ★ P3-9（为什么本条的变异不是"给 winmm 用主 thread_id"）：宿主 `recursive_mutex` 按**宿主线程**
//   归属，换 guest id 仍然会阻塞 ⇒ 那条变异不会让"阻塞"断言红。能红的是"不阻塞"：
//   把 `CriticalSectionTable::enter` 的 `blocking` 分支退化成 `try_lock`（拿不到立即 false）⇒
//   worker 在主线程 Leave 之前就返回 false ⇒ ①② 同时红。
//
// ★ 收尾口径：worker 自己 `Leave`（⛔ 主线程不 `releaseAll` rescue —— `recursive_mutex` 的
//   `unlock` 是线程归属操作）。若 worker 因缺陷永久阻塞，主线程用**有界等待**（看门狗）让进程
//   以非 0 退出，而不是挂死整条 CTest。
//
// ★ 夹具：真 `Machine` + `WinmmContext`（第二 `X86` / 自己的树）；`cs_table` 与 guest 内存由
//   `WinmmContext::prepare` 的整份拷贝共享。P3-7：`initBare` 不建主 TEB ⇒ 自己铺一页。
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <thread>

#include "check.h"
#include "fixture.h"
#include "interp/machine.h"
#include "runtime/sync_guest.h"
#include "runtime/winmm_context.h"
#include "win32-shim/register.h"

namespace {

// `CRITICAL_SECTION` 的 guest 布局（真源 `kernel32_sync.cpp:126-128`；这里只读，不改语义）。
constexpr std::uint32_t kCsRecursionCountOff = 0x08u;
constexpr std::uint32_t kCsOwningThreadOff = 0x0Cu;
constexpr std::uint32_t kCsBytes = 0x18u;

// 看门狗：只在"本该被唤醒却没醒"时触发；不是正常路径的判据。
constexpr std::chrono::seconds kWatchdog{10};

// 照 `tests/seh.cpp` / `tests/winmm_context.cpp` 的夹具先例铺主 TEB（P3-7）。
bool setupMainTeb(lift::Machine& m) {
    const lift::GuestLayout& layout = m.layout();
    const std::uint32_t teb = layout.teb_ea;
    if (!m.mem().commitZeroed(teb, 0x1000u, lift::RegionKind::Teb, "fixture-main-teb")) return false;
    m.mem().wr32(teb + 0x00u, 0xFFFFFFFFu);
    m.mem().wr32(teb + 0x04u, layout.stack_top);
    m.mem().wr32(teb + 0x08u, layout.stack_top - layout.stack_size);
    m.mem().wr32(teb + 0x18u, teb);
    m.mem().wr32(teb + 0x24u, 0x00001004u);
    m.mem().wr32(teb + 0x2Cu, layout.tls_array_ea);
    m.mem().wr32(teb + 0x30u, layout.peb_ea);
    m.cpu().fs_base = teb;
    return true;
}

// 看门狗失败：直接 `_Exit(1)`（红），⛔ 不 `join` 一个可能永久阻塞的线程（那会把 CTest 挂死）。
[[noreturn]] void watchdogFail(const char* what) {
    std::fprintf(stderr, "FAIL [winmm-cs-block] %s（看门狗 %lld s）⇒ worker 永久阻塞，按失败退出\n", what,
                 static_cast<long long>(kWatchdog.count()));
    std::fflush(stderr);
    std::_Exit(1);
}

}  // namespace

int main() {
    using namespace lift_test;

    lift_fixture::Fixture f;
    LIFT_CHECK(f.ok);
    if (!f.ok) return finish("winmm-cs-block");
    lift::Machine& m = f.m;

    // 直接路径（`guestEnterCriticalSectionAs`）不需要 shim 桩；但仍按产品装配注册 kernel32，
    // 让夹具与 `winmm-second-context` 同形（⛔ 本用例不调任何 shim）。
    lift::registerKernel32Shims(m.shims());

    g_current_case = "winmm-cs-block/prepare";
    if (!setupMainTeb(m)) {
        LIFT_CHECK(false);
        return finish("winmm-cs-block");
    }
    const lift::GuestLayout& layout = m.layout();

    // 被争用的 guest 临界区：已提交的一块 0x18 字节、全 0。
    const std::uint32_t cs_ea = f.zeroData(kCsBytes);
    LIFT_CHECK(cs_ea != 0);

    lift::X86 source = m.cpu();
    lift::guestToken().arm();
    lift::WinmmContext ctx;
    {
        const lift::GuestToken::Guard guard(lift::guestToken());
        std::string err;
        const bool ok = ctx.prepare(source, layout, m.mem(), nullptr, nullptr, &err);
        LIFT_CHECK(ok);
        if (!ok) {
            std::fprintf(stderr, "WinmmContext::prepare 失败：%s\n", err.c_str());
            return finish("winmm-cs-block");
        }
    }
    LIFT_CHECK(ctx.prepared());

    // 共享面：guest 内存与 CS 表必须是**同一个**（否则两条流根本不在争同一把锁）。
    LIFT_CHECK(ctx.cpu().mem == &m.mem());
    LIFT_CHECK(ctx.cpu().cs_table != nullptr);
    LIFT_CHECK(ctx.cpu().cs_table == m.cpu().cs_table);

    const std::uint32_t main_tid = m.cpu().shim.thread_id;
    const std::uint32_t worker_tid = ctx.threadId();
    LIFT_CHECK_NE_U32(worker_tid, main_tid);

    // ---- 阻塞阶段（设计 §8 的锚：`winmm-cs-block/blocks`）----
    g_current_case = "winmm-cs-block/blocks";

    // 主线程先 Enter（blocking=true）
    {
        std::string err;
        const bool ok = lift::guestEnterCriticalSectionAs(m.cpu(), cs_ea, main_tid, &err);
        LIFT_CHECK(ok);
        if (!ok) std::fprintf(stderr, "主线程 Enter 失败：%s\n", err.c_str());
    }
    LIFT_CHECK_EQ_U32(m.mem().rd32(cs_ea + kCsOwningThreadOff), main_tid);
    LIFT_CHECK_EQ_U32(m.mem().rd32(cs_ea + kCsRecursionCountOff), 1u);
    LIFT_CHECK_EQ_U32(lift::guestCriticalSectionOwner(m.cpu(), cs_ea), main_tid);

    // ---- worker：在另一条宿主线程上 Enter（必须阻塞到主线程 Leave）----
    const std::thread::id main_id = std::this_thread::get_id();
    std::mutex mu;
    std::condition_variable cv;
    bool about_to_enter = false;  // worker 已准备调 Enter
    bool entered = false;         // worker 的 Enter 已返回
    bool may_leave = false;       // 主线程已验完 guest 账本，允许 worker Leave
    bool worker_other_thread = false;  // 设计 §7.2：worker 真的在另一条宿主线程上
    bool worker_enter_ok = false;
    std::string worker_err;
    bool worker_leave_ok = false;
    std::string worker_leave_err;

    std::thread worker([&] {
        worker_other_thread = std::this_thread::get_id() != main_id;
        {
            const std::lock_guard<std::mutex> lk(mu);
            about_to_enter = true;
        }
        cv.notify_all();
        const bool ok = lift::guestEnterCriticalSectionAs(ctx.cpu(), cs_ea, worker_tid, &worker_err);
        {
            const std::lock_guard<std::mutex> lk(mu);
            worker_enter_ok = ok;
            entered = true;
        }
        cv.notify_all();
        {
            std::unique_lock<std::mutex> lk(mu);
            cv.wait(lk, [&] { return may_leave; });
        }
        if (ok) {
            worker_leave_ok =
                lift::guestLeaveCriticalSectionAs(ctx.cpu(), cs_ea, worker_tid, &worker_leave_err);
        }
    });

    // 等 worker 真的走到 Enter 之前。
    {
        std::unique_lock<std::mutex> lk(mu);
        if (!cv.wait_for(lk, kWatchdog, [&] { return about_to_enter; })) {
            watchdogFail("worker 没有走到 Enter 之前（about_to_enter 未置位）");
        }
    }

    // 主线程仍持锁 ⇒ worker 的 Enter 不许返回。这是"阻塞"的直接证据；⛔ 不是睡一觉再看。
    {
        std::unique_lock<std::mutex> lk(mu);
        const bool returned_while_held =
            cv.wait_for(lk, std::chrono::milliseconds(1000), [&] { return entered; });
        LIFT_CHECK(!returned_while_held);
        LIFT_CHECK(!entered);
    }
    // guest 账本此刻仍必须属于主线程（worker 若真拿到锁，会写 OwningThread / RecursionCount）。
    LIFT_CHECK_EQ_U32(m.mem().rd32(cs_ea + kCsOwningThreadOff), main_tid);
    LIFT_CHECK_EQ_U32(m.mem().rd32(cs_ea + kCsRecursionCountOff), 1u);

    // ---- 主线程 Leave ⇒ worker 才可以继续 ----
    // ★ R1：这之后**不再**读 guest 账本（worker 可能已被 `unlock()` 唤醒并写 OwningThread /
    //   RecursionCount ⇒ 未同步读写）。最终清零在 `worker.join()` 之后读。
    {
        std::string err;
        const bool ok = lift::guestLeaveCriticalSectionAs(m.cpu(), cs_ea, main_tid, &err);
        LIFT_CHECK(ok);
        if (!ok) std::fprintf(stderr, "主线程 Leave 失败：%s\n", err.c_str());
    }

    {
        std::unique_lock<std::mutex> lk(mu);
        if (!cv.wait_for(lk, kWatchdog, [&] { return entered; })) {
            watchdogFail("主线程 Leave 之后 worker 的 Enter 仍未返回");
        }
    }
    LIFT_CHECK(worker_enter_ok);
    if (!worker_enter_ok) std::fprintf(stderr, "worker Enter 失败：%s\n", worker_err.c_str());

    // worker 现在持有：guest 账本换成 worker 的 id，递归计数回到 1。
    LIFT_CHECK_EQ_U32(m.mem().rd32(cs_ea + kCsOwningThreadOff), worker_tid);
    LIFT_CHECK_EQ_U32(m.mem().rd32(cs_ea + kCsRecursionCountOff), 1u);
    LIFT_CHECK_EQ_U32(lift::guestCriticalSectionOwner(ctx.cpu(), cs_ea), worker_tid);

    // 放行 worker 自己 Leave，然后 join。
    {
        const std::lock_guard<std::mutex> lk(mu);
        may_leave = true;
    }
    cv.notify_all();
    worker.join();

    LIFT_CHECK(worker_other_thread);  // 设计 §7.2：两条**真宿主线程**，不是主线程上的拷贝
    LIFT_CHECK(worker_leave_ok);
    if (!worker_leave_ok) std::fprintf(stderr, "worker Leave 失败：%s\n", worker_leave_err.c_str());
    LIFT_CHECK_EQ_U32(m.mem().rd32(cs_ea + kCsOwningThreadOff), 0u);
    LIFT_CHECK_EQ_U32(m.mem().rd32(cs_ea + kCsRecursionCountOff), 0u);
    LIFT_CHECK_EQ_U32(lift::guestCriticalSectionOwner(m.cpu(), cs_ea), 0u);

    // ---- 令牌不变式（纯夹具里 `YieldGuard` 无令牌 ⇒ no-op，但不许记违规）----
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(lift::guestToken().violations()), 0);
    LIFT_CHECK(lift::guestToken().maxConcurrent() <= 1);

    return finish("winmm-cs-block");
}
