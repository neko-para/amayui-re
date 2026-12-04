// emulator-lift · 同步族扩展夹具（pure：guest 侧自造调用序列，不碰游戏 / LFS）
//
// 判据（plan §5 A5 / §4 D6 "同步族"）：本轮从 stub 变真实现的每一条都要有**行为**断言，
// 而且断言要能红 —— 不是"返回 1 就算过"：
//   ① SList 的链表序（LIFO）、Depth、Flush 的返回值（整条链）按文档；
//   ② **命名对象**：`Create*` 命中同名 ⇒ 同一对象（183）；`Open*` 按名字打开**同一个对象**
//      （通过一个句柄 SetEvent、另一个句柄 Wait 成功）；名字**大小写敏感**；找不到 ⇒ 0 + 2；
//      种类不符 ⇒ 0 + 2；
//   ③ `DuplicateHandle`：新句柄 ≠ 旧句柄、指向同一对象、`DUPLICATE_SAME_ACCESS`、引用计数
//      （关掉一个之后另一个仍然可用；关第二个才销毁）；
//   ④ `SignalObjectAndWait` = signal 后 wait（两个对象的最终状态都要对）；
//   ⑤ `*Ex` / `SleepEx` 的返回值与 `bAlertable` 的语义缺口（永不 WAIT_IO_COMPLETION）；
//      虚拟时钟按 ms 前进；
//   ⑥ `SwitchToThread` 返回 0（无其它就绪线程）、`GetThreadPriority` 对当前线程返回 0。
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <string>
#include <thread>
#include <vector>

#include "check.h"
#include "fixture.h"
#include "runtime/guest_token.h"
#include "interp/machine.h"
#include "win32-shim/register.h"

namespace {

using lift_fixture::Fixture;

constexpr std::uint32_t kSentinel = lift_fixture::kSentinel;
constexpr std::uint32_t kWaitObject0 = 0u;
constexpr std::uint32_t kWaitTimeout = 258u;
constexpr std::uint32_t kErrFileNotFound = 2u;
constexpr std::uint32_t kErrAccessDenied = 5u;
constexpr std::uint32_t kErrInvalidHandle = 6u;
constexpr std::uint32_t kErrAlreadyExists = 183u;

// 访问位（与 kernel32_sync.cpp 同一组 Win32 数值）
constexpr std::uint32_t kEventModifyState = 0x0002u;
constexpr std::uint32_t kSynchronize = 0x00100000u;
constexpr std::uint32_t kDuplicateCloseSource = 0x00000001u;
constexpr std::uint32_t kDuplicateSameAccess = 0x00000002u;
constexpr std::uint32_t kCurrentProcess = 0xFFFFFFFFu;

}  // namespace

int main() {
    using namespace lift_test;

    // ① SList：LIFO 序 / Depth / Flush 返回整条链
    {
        g_current_case = "slist-lifo";
        Fixture f;
        lift::registerSyncShims(f.m.shims());
        LIFT_CHECK(f.ok);
        const std::uint32_t init = f.use("InitializeSListHead");
        const std::uint32_t push = f.use("InterlockedPushEntrySList");
        const std::uint32_t pop = f.use("InterlockedPopEntrySList");
        const std::uint32_t flush = f.use("InterlockedFlushSList");
        const std::uint32_t depth = f.use("QueryDepthSList");
        const std::uint32_t head = f.zeroData(8);
        const std::uint32_t e1 = f.zeroData(4);
        const std::uint32_t e2 = f.zeroData(4);
        const std::uint32_t e3 = f.zeroData(4);

        // 先把 header 写成非 0，验证 InitializeSListHead 真的清满 8 字节（Depth 也必须清）
        f.m.mem().wr32(head, 0xDEADBEEFu);
        f.m.mem().wr16(head + 4u, 7u);
        LIFT_CHECK_EQ_U32(f.call(init, {head}), 0u);
        LIFT_CHECK_MEM_U32(f.m.mem(), head, 0u);
        LIFT_CHECK_EQ_U32(f.m.mem().rd16(head + 4u), 0u);

        LIFT_CHECK_EQ_U32(f.call(push, {head, e1}), 0u);  // 空表 ⇒ 返回 NULL
        LIFT_CHECK_EQ_U32(f.call(push, {head, e2}), e1);
        LIFT_CHECK_EQ_U32(f.call(push, {head, e3}), e2);
        LIFT_CHECK_EQ_U32(f.call(depth, {head}), 3u);
        LIFT_CHECK_MEM_U32(f.m.mem(), e3, e2);  // 表头是 e3 ⇒ e3.Next = e2
        LIFT_CHECK_EQ_U32(f.call(pop, {head}), e3);
        LIFT_CHECK_EQ_U32(f.call(pop, {head}), e2);
        LIFT_CHECK_EQ_U32(f.call(depth, {head}), 1u);
        LIFT_CHECK_EQ_U32(f.call(pop, {head}), e1);
        LIFT_CHECK_EQ_U32(f.call(pop, {head}), 0u);  // 空 ⇒ NULL
        LIFT_CHECK_EQ_U32(f.call(depth, {head}), 0u);

        LIFT_CHECK_EQ_U32(f.call(push, {head, e1}), 0u);
        LIFT_CHECK_EQ_U32(f.call(push, {head, e2}), e1);
        LIFT_CHECK_EQ_U32(f.call(flush, {head}), e2);  // 整条链（表头 e2）
        LIFT_CHECK_MEM_U32(f.m.mem(), head, 0u);
        LIFT_CHECK_EQ_U32(f.m.mem().rd16(head + 4u), 0u);
        LIFT_CHECK_EQ_U32(f.call(flush, {head}), 0u);  // 再 flush ⇒ NULL
        LIFT_CHECK(f.ok);
    }

    // ② 命名事件：Create 命中同名 ⇒ 同一对象 + 183；Open 按名字打开同一对象；
    //    名字大小写敏感；找不到 ⇒ 0 + ERROR_FILE_NOT_FOUND
    {
        g_current_case = "named-event-open";
        Fixture f;
        lift::registerSyncShims(f.m.shims());
        LIFT_CHECK(f.ok);
        const std::uint32_t create = f.use("CreateEventA");
        const std::uint32_t open = f.use("OpenEventA");
        const std::uint32_t set = f.use("SetEvent");
        const std::uint32_t wait = f.use("WaitForSingleObject");
        const std::uint32_t close = f.use("CloseHandle");
        const std::uint32_t name = f.cstr("LiftEvent1");
        const std::uint32_t other_case = f.cstr("liftevent1");
        const std::uint32_t missing = f.cstr("NoSuchObject");

        const std::uint32_t h1 = f.call(create, {0u, 0u, 0u, name});
        LIFT_CHECK_NE_U32(h1, 0u);
        const std::uint32_t h2 = f.call(create, {0u, 1u, 0u, name});  // 同名 ⇒ 同一对象
        LIFT_CHECK_NE_U32(h2, h1);
        LIFT_CHECK_EQ_U32(f.m.cpu().shim.last_error, kErrAlreadyExists);

        const std::uint32_t h3 = f.call(open, {kEventModifyState | kSynchronize, 0u, name});
        LIFT_CHECK_NE_U32(h3, 0u);
        LIFT_CHECK_NE_U32(h3, h1);

        // 通过 h3 置位 ⇒ 通过 h1 等到（同一对象）
        LIFT_CHECK_EQ_U32(f.call(set, {h3}), 1u);
        LIFT_CHECK_EQ_U32(f.call(wait, {h1, 0u}), kWaitObject0);

        // 大小写不同 ⇒ 不是同一个名字（文档："Name comparisons are case sensitive"）
        LIFT_CHECK_EQ_U32(f.call(open, {kEventModifyState, 0u, other_case}), 0u);
        LIFT_CHECK_EQ_U32(f.m.cpu().shim.last_error, kErrFileNotFound);
        // 不存在 ⇒ 0 + 2
        LIFT_CHECK_EQ_U32(f.call(open, {kEventModifyState, 0u, missing}), 0u);
        LIFT_CHECK_EQ_U32(f.m.cpu().shim.last_error, kErrFileNotFound);
        // 名字为 NULL ⇒ 0 + 87
        LIFT_CHECK_EQ_U32(f.call(open, {kEventModifyState, 0u, 0u}), 0u);
        LIFT_CHECK_EQ_U32(f.m.cpu().shim.last_error, 87u);

        LIFT_CHECK_EQ_U32(f.call(close, {h1}), 1u);
        LIFT_CHECK_EQ_U32(f.call(close, {h2}), 1u);
        LIFT_CHECK_EQ_U32(f.call(close, {h3}), 1u);
        // 三个句柄都关了 ⇒ 名字消失
        LIFT_CHECK_EQ_U32(f.call(open, {kEventModifyState, 0u, name}), 0u);
        LIFT_CHECK_EQ_U32(f.m.cpu().shim.last_error, kErrFileNotFound);
        LIFT_CHECK(f.ok);
    }

    // ③ 命名信号量 / 互斥量：种类不符 ⇒ 0 + 2；信号量计数经打开的句柄释放
    {
        g_current_case = "named-semaphore-mutex";
        Fixture f;
        lift::registerSyncShims(f.m.shims());
        LIFT_CHECK(f.ok);
        const std::uint32_t mcreate = f.use("CreateMutexA");
        const std::uint32_t mopen = f.use("OpenMutexA");
        const std::uint32_t screate = f.use("CreateSemaphoreA");
        const std::uint32_t sopen = f.use("OpenSemaphoreA");
        const std::uint32_t srelease = f.use("ReleaseSemaphore");
        const std::uint32_t close = f.use("CloseHandle");
        const std::uint32_t mtx_name = f.cstr("LiftMutex1");
        const std::uint32_t sem_name = f.cstr("LiftSem1");

        const std::uint32_t mh = f.call(mcreate, {0u, 0u, mtx_name});
        LIFT_CHECK_NE_U32(mh, 0u);
        LIFT_CHECK_NE_U32(f.call(mopen, {kSynchronize, 0u, mtx_name}), 0u);
        // 用 OpenSemaphoreA 打开一个互斥量的名字 ⇒ 种类不符 ⇒ 0 + ERROR_FILE_NOT_FOUND
        LIFT_CHECK_EQ_U32(f.call(sopen, {0x0001u, 0u, mtx_name}), 0u);
        LIFT_CHECK_EQ_U32(f.m.cpu().shim.last_error, kErrFileNotFound);

        const std::uint32_t sh = f.call(screate, {0u, 1u, 2u, sem_name});
        LIFT_CHECK_NE_U32(sh, 0u);
        const std::uint32_t sh2 = f.call(sopen, {0x0001u, 0u, sem_name});
        LIFT_CHECK_NE_U32(sh2, 0u);
        // 通过 sh2 释放 1 ⇒ 上一计数 = 1（同一对象）
        const std::uint32_t prev_ea = f.u32data(0xDEADBEEFu);
        LIFT_CHECK_EQ_U32(f.call(srelease, {sh2, 1u, prev_ea}), 1u);
        LIFT_CHECK_MEM_U32(f.m.mem(), prev_ea, 1u);
        // 再释放 1 ⇒ 超过 max=2 ⇒ 0 + 298
        LIFT_CHECK_EQ_U32(f.call(srelease, {sh, 1u, 0u}), 0u);
        LIFT_CHECK_EQ_U32(f.m.cpu().shim.last_error, 298u);

        LIFT_CHECK_EQ_U32(f.call(close, {mh}), 1u);
        LIFT_CHECK_EQ_U32(f.call(close, {sh}), 1u);
        LIFT_CHECK_EQ_U32(f.call(close, {sh2}), 1u);
        LIFT_CHECK(f.ok);
    }

    // ④ DuplicateHandle：新句柄指向同一对象；引用计数（关一个不销毁，关完才销毁）
    {
        g_current_case = "duplicate-handle";
        Fixture f;
        lift::registerSyncShims(f.m.shims());
        LIFT_CHECK(f.ok);
        const std::uint32_t create = f.use("CreateEventA");
        const std::uint32_t dup = f.use("DuplicateHandle");
        const std::uint32_t set = f.use("SetEvent");
        const std::uint32_t wait = f.use("WaitForSingleObject");
        const std::uint32_t close = f.use("CloseHandle");
        const std::uint32_t out = f.u32data(0xDEADBEEFu);

        const std::uint32_t h1 = f.call(create, {0u, 1u, 0u, 0u});  // 手动复位事件
        LIFT_CHECK_NE_U32(h1, 0u);
        LIFT_CHECK_EQ_U32(f.call(dup, {kCurrentProcess, h1, kCurrentProcess, out, 0u, 0u,
                                       kDuplicateSameAccess}),
                          1u);
        const std::uint32_t h2 = f.m.mem().rd32(out);
        LIFT_CHECK_NE_U32(h2, 0u);
        LIFT_CHECK_NE_U32(h2, h1);

        // 通过副本置位 ⇒ 原件等到（同一对象；手动复位 ⇒ 不会被消费掉）
        LIFT_CHECK_EQ_U32(f.call(set, {h2}), 1u);
        LIFT_CHECK_EQ_U32(f.call(wait, {h1, 0u}), kWaitObject0);
        // 关掉原件 ⇒ 对象仍在（还有副本句柄），副本还能用
        LIFT_CHECK_EQ_U32(f.call(close, {h1}), 1u);
        LIFT_CHECK_EQ_U32(f.call(set, {h2}), 1u);
        LIFT_CHECK_EQ_U32(f.call(close, {h2}), 1u);
        // ⚠ 两个都关了之后**不能**再拿 h2 调 SetEvent：无效句柄按设计会 abort（响亮失败），
        //   不是返回 FALSE —— 那条路径是进程级的，测它等于杀掉夹具。

        // 目标指针为 NULL ⇒ 仍然复制成功（文档的向后兼容路径），但没有句柄可回传
        const std::uint32_t h3 = f.call(create, {0u, 1u, 0u, 0u});
        LIFT_CHECK_EQ_U32(f.call(dup, {kCurrentProcess, h3, kCurrentProcess, 0u, 0u, 0u,
                                       kDuplicateSameAccess}),
                          1u);
        LIFT_CHECK_EQ_U32(f.call(close, {h3}), 1u);
        LIFT_CHECK(f.ok);
    }

    // ⑤ SignalObjectAndWait = signal + wait（两个对象的最终状态都要对）
    {
        g_current_case = "signal-object-and-wait";
        Fixture f;
        lift::registerSyncShims(f.m.shims());
        LIFT_CHECK(f.ok);
        const std::uint32_t create = f.use("CreateEventA");
        const std::uint32_t sowa = f.use("SignalObjectAndWait");
        const std::uint32_t wait = f.use("WaitForSingleObject");
        const std::uint32_t close = f.use("CloseHandle");

        const std::uint32_t signal_me = f.call(create, {0u, 1u, 0u, 0u});  // 手动复位，初始未置位
        const std::uint32_t wait_on = f.call(create, {0u, 0u, 1u, 0u});    // 自动复位，初始已置位
        LIFT_CHECK_NE_U32(signal_me, 0u);
        LIFT_CHECK_NE_U32(wait_on, 0u);

        LIFT_CHECK_EQ_U32(f.call(sowa, {signal_me, wait_on, 0u, 0u}), kWaitObject0);
        // 第一个对象被置位（手动 ⇒ 等得到且不消费）
        LIFT_CHECK_EQ_U32(f.call(wait, {signal_me, 0u}), kWaitObject0);
        // 第二个对象被消费掉（自动复位）⇒ 再等超时
        LIFT_CHECK_EQ_U32(f.call(wait, {wait_on, 0u}), kWaitTimeout);
        LIFT_CHECK_EQ_U32(f.call(close, {signal_me}), 1u);
        LIFT_CHECK_EQ_U32(f.call(close, {wait_on}), 1u);
        LIFT_CHECK(f.ok);
    }

    // ⑥ *Ex 与 SleepEx：返回值差异 / alertable 语义缺口 / 虚拟时钟前进
    {
        g_current_case = "ex-waits-and-sleep";
        Fixture f;
        lift::registerSyncShims(f.m.shims());
        LIFT_CHECK(f.ok);
        const std::uint32_t create = f.use("CreateEventA");
        const std::uint32_t wait1 = f.use("WaitForSingleObjectEx");
        const std::uint32_t waitn = f.use("WaitForMultipleObjectsEx");
        const std::uint32_t set = f.use("SetEvent");
        const std::uint32_t sleep = f.use("SleepEx");
        const std::uint32_t close = f.use("CloseHandle");

        const std::uint32_t a = f.call(create, {0u, 1u, 0u, 0u});  // 未置位
        const std::uint32_t b = f.call(create, {0u, 1u, 1u, 0u});  // 已置位
        LIFT_CHECK_NE_U32(a, 0u);
        LIFT_CHECK_NE_U32(b, 0u);

        LIFT_CHECK_EQ_U32(f.call(wait1, {a, 0u, 1u}), kWaitTimeout);  // alertable 也不会 IO_COMPLETION
        LIFT_CHECK_EQ_U32(f.call(wait1, {b, 0u, 1u}), kWaitObject0);
        // 多对象：第 2 个被置位 ⇒ WAIT_OBJECT_0 + 1
        const std::uint32_t arr = f.zeroData(8);
        f.m.mem().wr32(arr, a);
        f.m.mem().wr32(arr + 4u, b);
        LIFT_CHECK_EQ_U32(f.call(waitn, {2u, arr, 0u, 0u, 0u}), kWaitObject0 + 1u);
        // bWaitAll=TRUE：a 未 signaled ⇒ 轮询（timeout=0）⇒ WAIT_TIMEOUT
        LIFT_CHECK_EQ_U32(f.call(waitn, {2u, arr, 1u, 0u, 0u}), kWaitTimeout);
        // 把 a 也置位 ⇒ 全部 signaled ⇒ WAIT_OBJECT_0（并逐个消费）
        LIFT_CHECK_EQ_U32(f.call(set, {a}), 1u);
        LIFT_CHECK_EQ_U32(f.call(waitn, {2u, arr, 1u, 0u, 0u}), kWaitObject0);
        // ⚠ 无效句柄按设计**响亮失败**（HandleTable::invalidHandle → abort），所以这里不测
        //   "invalid handle ⇒ WAIT_FAILED"：那条路径是进程级的，测它等于杀掉夹具。

        const std::uint64_t before = f.m.clock().now100ns();
        LIFT_CHECK_EQ_U32(f.call(sleep, {25u, 1u}), 0u);
        const std::uint64_t after = f.m.clock().now100ns();
        // ★ 时钟唯一档 = 墙钟（2026-11-27 起）：`SleepEx(25)` 是**真睡 25 ms**，墙钟自然前进；
        //   ⛔ 不再"只 yield 立即返回"（那会让引擎的定时器 / 影片等待变成全速忙轮询）。
        //   调度粒度允许 1 ms 误差 ⇒ 钉住"至少 24 ms"，不钉上界（负载下可以更长）。
        const std::int64_t delta = static_cast<std::int64_t>(after - before);
        LIFT_CHECK(delta >= 24 * 10000);

        LIFT_CHECK_EQ_U32(f.call(close, {a}), 1u);
        LIFT_CHECK_EQ_U32(f.call(close, {b}), 1u);
        LIFT_CHECK(f.ok);
    }

    // ⑥b Sleep 阻塞前必须让出令牌（否则音频 feeder / mixer 会被挡整个 Sleep 时长）
    {
        g_current_case = "sleep-yields-token";
        Fixture f;
        lift::registerSyncShims(f.m.shims());
        LIFT_CHECK(f.ok);
        const std::uint32_t sleep = f.use("Sleep");
        auto& token = lift::guestToken();
        token.acquire();  // 模拟 ShimRegistry::invoke 的持有
        std::atomic<bool> ready{false};
        std::atomic<bool> got{false};
        std::thread other([&] {
            ready.store(true, std::memory_order_release);
            token.acquire();  // Sleep 的 YieldGuard 期间应能拿到
            got.store(true, std::memory_order_release);
            token.release();
        });
        while (!ready.load(std::memory_order_acquire)) std::this_thread::yield();
        LIFT_CHECK_EQ_U32(f.call(sleep, {50u}), 0u);
        token.release();
        other.join();
        LIFT_CHECK(got.load(std::memory_order_acquire));
    }

    // ⑦ SwitchToThread / GetThreadPriority
    {
        g_current_case = "switch-and-thread-priority";
        Fixture f;
        lift::registerSyncShims(f.m.shims());
        LIFT_CHECK(f.ok);
        const std::uint32_t sw = f.use("SwitchToThread");
        const std::uint32_t prio = f.use("GetThreadPriority");
        LIFT_CHECK_EQ_U32(f.call(sw, {}), 0u);  // 没有其它就绪线程 ⇒ 0
        LIFT_CHECK_EQ_U32(f.call(prio, {0xFFFFFFFEu}), 0u);  // THREAD_PRIORITY_NORMAL
        LIFT_CHECK_EQ_U32(f.call(prio, {0x00001234u}), 0x7FFFFFFFu);  // ERROR_RETURN
        LIFT_CHECK_EQ_U32(f.m.cpu().shim.last_error, kErrInvalidHandle);
        LIFT_CHECK(f.ok);
    }

    // ⑧ 伪线程（用户 2026-11-05 裁决）：CreateThread 只发句柄，不执行 start routine；
    //    ResumeThread 返回旧挂起计数，SetThreadPriority / 亲和性按单核单线程成功。
    {
        g_current_case = "pseudo-thread";
        Fixture f;
        lift::registerSyncShims(f.m.shims());
        LIFT_CHECK(f.ok);
        const std::uint32_t create = f.use("CreateThread");
        const std::uint32_t resume = f.use("ResumeThread");
        const std::uint32_t set_prio = f.use("SetThreadPriority");
        const std::uint32_t get_prio = f.use("GetThreadPriority");
        const std::uint32_t set_aff = f.use("SetThreadAffinityMask");
        const std::uint32_t get_aff = f.use("GetProcessAffinityMask");
        const std::uint32_t close = f.use("CloseHandle");
        const std::uint32_t id_out = f.u32data(0xDEADBEEFu);
        const std::uint32_t proc_mask = f.u32data(0xDEADBEEFu);
        const std::uint32_t sys_mask = f.u32data(0xDEADBEEFu);
        const std::uint32_t start_ea = 0x00402000u;  // 不会被调用；若被调用会停在没有代码的 EA
        const std::uint32_t param = 0x00ABCDEFu;

        const std::uint32_t h = f.call(create, {0u, 0u, start_ea, param, 4u, id_out});
        LIFT_CHECK_NE_U32(h, 0u);
        LIFT_CHECK_NE_U32(f.m.mem().rd32(id_out), 0xDEADBEEFu);
        LIFT_CHECK_EQ_U32(f.m.mem().rd32(id_out), 0x00001008u);
        // CREATE_SUSPENDED ⇒ 旧计数 1；再 resume ⇒ 0
        LIFT_CHECK_EQ_U32(f.call(resume, {h}), 1u);
        LIFT_CHECK_EQ_U32(f.call(resume, {h}), 0u);
        LIFT_CHECK_EQ_U32(f.call(set_prio, {h, 2u}), 1u);
        LIFT_CHECK_EQ_U32(f.call(get_prio, {h}), 0u);
        LIFT_CHECK_EQ_U32(f.call(set_aff, {h, 1u}), 1u);
        LIFT_CHECK_EQ_U32(f.call(get_aff, {0xFFFFFFFFu, proc_mask, sys_mask}), 1u);
        LIFT_CHECK_EQ_U32(f.m.mem().rd32(proc_mask), 1u);
        LIFT_CHECK_EQ_U32(f.m.mem().rd32(sys_mask), 1u);
        LIFT_CHECK_EQ_U32(f.call(close, {h}), 1u);
        LIFT_CHECK(f.ok);
    }

    // ⑨ DuplicateHandle：`dwDesiredAccess` 降级 + 伪句柄（S6-5）
    //
    // 判据（Windows 文档）：
    //   ① `dwDesiredAccess` 是**新句柄**的访问位；不带 DUPLICATE_SAME_ACCESS 时按它授予
    //      ⇒ 复制成 0 的句柄**不许**改状态（旧实现的 `access == 0 ⇒ 放行` 短路是错的）；
    //   ② 源是 `GetCurrentThread()` / `GetCurrentProcess()` 伪句柄时，DuplicateHandle 会把它
    //      **转成真句柄**（旧实现直接 FALSE + 6）；
    //   ③ `hTargetProcessHandle` 为 NULL 只允许配 DUPLICATE_CLOSE_SOURCE；带它时源句柄总被关。
    {
        g_current_case = "duplicate-access-and-pseudo";
        Fixture f;
        lift::registerSyncShims(f.m.shims());
        LIFT_CHECK(f.ok);
        const std::uint32_t create = f.use("CreateEventA");
        const std::uint32_t dup = f.use("DuplicateHandle");
        const std::uint32_t set = f.use("SetEvent");
        const std::uint32_t close = f.use("CloseHandle");
        const std::uint32_t out = f.u32data(0xDEADBEEFu);
        const std::uint32_t kCurrentThread = 0xFFFFFFFEu;

        // a) 复制成 dwDesiredAccess=0（不带 SAME_ACCESS）⇒ 句柄存在、但不许改状态；源句柄不受影响
        const std::uint32_t h1 = f.call(create, {0u, 1u, 0u, 0u});  // 手动复位事件
        LIFT_CHECK_NE_U32(h1, 0u);
        LIFT_CHECK_EQ_U32(f.call(dup, {kCurrentProcess, h1, kCurrentProcess, out, 0u, 0u, 0u}),
                          1u);
        const std::uint32_t h2 = f.m.mem().rd32(out);
        LIFT_CHECK_NE_U32(h2, 0u);
        LIFT_CHECK_NE_U32(h2, h1);
        f.m.cpu().shim.last_error = 0;
        LIFT_CHECK_EQ_U32(f.call(set, {h2}), 0u);
        LIFT_CHECK_EQ_U32(f.m.cpu().shim.last_error, kErrAccessDenied);
        LIFT_CHECK_EQ_U32(f.call(set, {h1}), 1u);  // 源句柄仍是 *_ALL_ACCESS
        LIFT_CHECK_EQ_U32(f.call(close, {h1}), 1u);
        LIFT_CHECK_EQ_U32(f.call(close, {h2}), 1u);

        // b) 伪句柄：GetCurrentThread() / GetCurrentProcess() 可复制成**真**句柄
        f.m.mem().wr32(out, 0xDEADBEEFu);
        LIFT_CHECK_EQ_U32(f.call(dup, {kCurrentProcess, kCurrentThread, kCurrentProcess, out, 0u,
                                       0u, kDuplicateSameAccess}),
                          1u);
        const std::uint32_t h3 = f.m.mem().rd32(out);
        LIFT_CHECK_NE_U32(h3, 0u);
        LIFT_CHECK_NE_U32(h3, 0xDEADBEEFu);
        f.m.mem().wr32(out, 0xDEADBEEFu);
        LIFT_CHECK_EQ_U32(f.call(dup, {kCurrentProcess, kCurrentProcess, kCurrentProcess, out, 0u,
                                       0u, kDuplicateSameAccess}),
                          1u);
        const std::uint32_t h4 = f.m.mem().rd32(out);
        LIFT_CHECK_NE_U32(h4, 0u);
        LIFT_CHECK_NE_U32(h4, h3);

        // c) 跨/伪进程句柄 ⇒ FALSE + ERROR_INVALID_HANDLE(6)（两个方向都拒；原来没有夹具）
        f.m.cpu().shim.last_error = 0;
        LIFT_CHECK_EQ_U32(f.call(dup, {0x12345678u, h3, kCurrentProcess, out, 0u, 0u,
                                       kDuplicateSameAccess}),
                          0u);
        LIFT_CHECK_EQ_U32(f.m.cpu().shim.last_error, kErrInvalidHandle);
        f.m.cpu().shim.last_error = 0;
        LIFT_CHECK_EQ_U32(f.call(dup, {kCurrentProcess, h3, 0x12345678u, out, 0u, 0u,
                                       kDuplicateSameAccess}),
                          0u);
        LIFT_CHECK_EQ_U32(f.m.cpu().shim.last_error, kErrInvalidHandle);

        // d) hTargetProcessHandle=NULL：无 CLOSE_SOURCE ⇒ FALSE + 87；带它 ⇒ 成功且源句柄被关
        const std::uint32_t h5 = f.call(create, {0u, 1u, 0u, 0u});
        LIFT_CHECK_NE_U32(h5, 0u);
        f.m.cpu().shim.last_error = 0;
        LIFT_CHECK_EQ_U32(
            f.call(dup, {kCurrentProcess, h5, 0u, out, 0u, 0u, kDuplicateSameAccess}), 0u);
        LIFT_CHECK_EQ_U32(f.m.cpu().shim.last_error, 87u);
        LIFT_CHECK_EQ_U32(f.call(set, {h5}), 1u);  // 失败的调用没有关掉源句柄
        LIFT_CHECK_EQ_U32(
            f.call(dup, {kCurrentProcess, h5, 0u, out, 0u, 0u,
                         kDuplicateSameAccess | kDuplicateCloseSource}),
            1u);
        f.m.cpu().shim.last_error = 0;
        LIFT_CHECK_EQ_U32(f.call(close, {h5}), 0u);  // 源句柄已被 CLOSE_SOURCE 关掉
        LIFT_CHECK_EQ_U32(f.m.cpu().shim.last_error, kErrInvalidHandle);

        LIFT_CHECK_EQ_U32(f.call(close, {h3}), 1u);
        LIFT_CHECK_EQ_U32(f.call(close, {h4}), 1u);
        std::printf("[case] duplicate-access-and-pseudo: a) 复制成 access=0 后 SetEvent(h2)=FALSE+%u、"
                    "SetEvent(h1)=TRUE；b) 伪句柄线程 ⇒ 0x%08X、进程 ⇒ 0x%08X；"
                    "c) 跨进程两个方向都 FALSE+%u；d) dst=NULL 无 CLOSE_SOURCE ⇒ FALSE+87，"
                    "带它 ⇒ TRUE 且源句柄不可再关（GLE=%u）\n",
                    kErrAccessDenied, h3, h4, kErrInvalidHandle, f.m.cpu().shim.last_error);
    }

    return finish("sync-ext");
}
