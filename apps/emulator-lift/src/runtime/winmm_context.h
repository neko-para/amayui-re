// emulator-lift · winmm 的**第二 guest 上下文**（设计 v2 §1.2 / §1.5 / §2.5；P3 的 C-1）
//
// ★ 本阶段（P3 · C-1）的边界（⛔ 不要按"已经接进产品"读）：
//   · `cpu_.winmm` **仍为空**（接服务是 P4）⇒ 本类没有产品调用者；
//   · 只被 `tests/winmm_context.cpp`（CTest `winmm-second-context`，pure 档）实例化；
//   · ⛔ 不接 shim / 不改 AOT / 不动 `kernel32_time.cpp` / `Machine::fireDueTimer`；
//   · C-2（SEH 串线 / CS 阻塞）与 C-3（原子闸）由后续阶段做 —— 本文件只把
//     `Seh` / `GuestCallStack` / `cs_table` 的**接缝**挂好（每上下文一台自己的 `Seh`）。
//
// ★ 它造的是什么：一份第二 `X86`（共享 mem / heap / handles / clock / shims / vfs / com /
//   cs_table / host / proc）+ 自己的 1 MiB guest 栈 / TEB / TLS 数组 / `Seh` / `GuestCallStack`。
//   逐项清单来自 `AudioEngine::setupFeederContext`（`audio.cpp:1482-1618`），差异有三处：
//     ① winmm 是**运行中懒启动** ⇒ `host_call_depth = {}` 必须自己清（音频靠 `aot_run.cpp`
//        的"先清、begin 之后再装"时序避开）；
//     ② winmm 有**自己的 TLS 数组**（`TEB+0x2C` 指它；位图仍是进程级的
//        `ProcessState::tls_bitmap_ea` —— ⚠ 位图不搬）；
//     ③ `BlockCache` 的 `unordered_map` 不是线程安全的 ⇒ `cache = nullptr`（P3-1；
//        与 AOT 档的 `audio_cpu_.cache` 同一处置）。
//
// ★ `prepare` 的执行位置：**调用方线程 / 持 guest 令牌**。它要提交三页并读主 TEB ——
//   前者改 `GuestMemory::regions_`（无锁容器），后者是布局读取 ⇒ 与音频同一先例（设计 §2.3）。
//   幂等：首次成功后不再重复；首次失败后**不重试**（已提交的页会被下一次 `committed()` 预检
//   判成冲突 ⇒ 重试只会得到"布局冲突"，掩盖第一次的真实原因）。
#pragma once

#include <cstdint>
#include <initializer_list>
#include <string>

#include "runtime/guest_call.h"
#include "runtime/seh.h"
#include "runtime/x86.h"

namespace lift {

struct GuestLayout;
struct ShimDef;
struct WinmmTimerFire;
class GuestMemory;
class WinmmTimerService;

// 第二 guest 上下文（P3 的 C-1）。
class WinmmContext {
public:
    WinmmContext() = default;
    WinmmContext(const WinmmContext&) = delete;
    WinmmContext& operator=(const WinmmContext&) = delete;

    // 装配（幂等；**调用方线程 / 持令牌**）。
    //
    // `teb_page`（可空）= 主 TEB 页的 **4 KiB 快照缓冲**（调用方拥有；`nullptr` ⇒ 从
    //   `source.fs_base` 读**活内存**，给测试 / 旧夹具）。
    //   ★ AOT 产品臂**必须**传快照：首次 arm 可能来自 audio feeder 线程，而 AOT 主循环不每块持令牌
    //     ⇒ `prepare` 里读主 TEB 活内存会与主线程的 `fs:[…]` 写并发（C0-1 的 TEB 页残余）。
    //   传了缓冲 ⇒ **只从缓冲读**，`source.fs_base` 指向的页不再被本函数读。
    //
    // 硬前置（不满足 ⇒ 返回 false + `err`，并记住失败，⛔ 不重试）：
    //   · `source.proc != nullptr`（否则第二份 `va_cursor` / 线程 id 发号器各自 bump）；
    //   · `source.host != nullptr`（`RaiseException` / `RtlUnwind` 的前置仍要求宿主服务）；
    //   · `source.shims != nullptr`；
    //   · `source.mem == &mem`（`mem` 参数就是这份地址空间）；
    //   · `source.fs_base != 0`；`teb_page == nullptr` 时还要求 `mem.committed(source.fs_base, 0x1000)`
    //     （整页拷主 TEB 的**源**；`Machine::initBare` 没有主 TEB，纯夹具要先自己铺 —— P3-7）。
    bool prepare(X86& source, const GuestLayout& layout, GuestMemory& mem, const void* teb_page,
                 WinmmTimerService* service, std::string* err);

    // 每轮回调前清一次状态机 / 运行状态（⛔ 不清已提交的页 / TEB / 栈）。
    void resetRun();

    // 铺一次 TimeProc 帧（设计 §1.5）：`esp = stack_top - 24`，5 个参数 + 返回地址，
    // GPR / eflags / FPU 初值，`eip = fire.proc`。帧不可写 ⇒ 返回 false + `err`。
    bool beginFrame(const WinmmTimerFire& fire, std::uint32_t return_ea, std::string* err);

    // 回调返回后校验 `esp == stack_top`（`retn 14h` 弹 24 字节）。不齐 ⇒ **响亮失败**
    // （`running=false` + `Trap` + `stop_why` 点名 esp 与差值）。
    bool endFrame(std::string* err);

    // =================================================================================
    // ★ 仅供测试 runner（`ShimOnlyRunner`）：把 `eip` 设成某个 shim 桩 EA，调注册表的
    //   **公开面**（`invoke` / `invokeById`），⛔ 不是产品执行路径。
    //   为什么在这里而不是测试文件里：它要写 `winmm_cpu_.esp / eip` 并读私有栈界；
    //   P4 的产品 runner 走 `lift_shim_id`（不经过本函数），两条路径不会混。
    // =================================================================================
    bool runShimOnly(ShimDef& def, std::initializer_list<std::uint32_t> args, std::uint32_t return_ea,
                     std::string* err);
    bool runShimOnlyById(std::uint32_t shim_id, std::initializer_list<std::uint32_t> args,
                         std::uint32_t return_ea, std::string* err);

    // ---- 只读面（诊断 / 守卫；⛔ 不要拿它当产品接口）----
    bool prepared() const { return prepared_; }
    X86& cpu() { return winmm_cpu_; }
    const X86& cpu() const { return winmm_cpu_; }
    Seh& seh() { return winmm_seh_; }
    const Seh& seh() const { return winmm_seh_; }
    GuestCallStack& calls() { return winmm_calls_; }
    const GuestCallStack& calls() const { return winmm_calls_; }
    std::uint32_t teb() const { return winmm_teb_; }
    std::uint32_t tlsArray() const { return winmm_tls_array_; }
    std::uint32_t stackTop() const { return stack_top_; }
    std::uint32_t stackSize() const { return stack_size_; }
    std::uint32_t fsBase() const { return winmm_cpu_.fs_base; }
    std::uint32_t esp() const { return winmm_cpu_.esp(); }
    std::uint32_t threadId() const { return winmm_cpu_.shim.thread_id; }

private:
    // 首次失败后记住原因，后续调用直接失败（⛔ 不重试）。
    bool fail(const char* what, std::string* err);
    // ShimOnlyRunner：在 winmm 栈顶下方铺一帧 `[esp]=return_ea` + 参数（不走真 guest）。
    bool layShimFrame(std::initializer_list<std::uint32_t> args, std::uint32_t return_ea,
                      std::string* err);

    X86 winmm_cpu_;
    Seh winmm_seh_;
    GuestCallStack winmm_calls_;
    std::uint32_t winmm_teb_ = 0;
    std::uint32_t winmm_tls_array_ = 0;
    std::uint32_t stack_top_ = 0;
    std::uint32_t stack_size_ = 0;
    bool prepared_ = false;
    std::string failure_;   // 非空 ⇒ prepare 已失败，不再重试
    std::string stop_text_;  // `stop_why` 的存储（`const char*` 的生命周期跟着本对象）
};

}  // namespace lift
