// emulator-lift · `WinmmTimerService::stop()` 的有界 join 守卫（设计 v2 §7.2 的 `winmm-stop-bound`）
//
// 判据（红了意味着什么）：
//   子进程里 FakeRunner 的回调**永久阻塞**，`Options::stop_join_ms = 50` ⇒ `stop()` 必须在
//   50 ms 上界处打印诊断并 `std::_Exit(6)`。父进程用 `runChild` 起本可执行文件自己
//   （`tests/support/subprocess.h`；Win32 `CreateProcessW` / POSIX `fork+execv`），
//   断言 **started && !timed_out && exit_code == 6**。
//   · 把有界等待改成无界（`cv_.wait(...)` / `join()`）⇒ 子进程挂住；子进程的测试侧看门狗 5 s 后
//     `_Exit(7)` ⇒ 父进程的 `== 6` 断言红（**不是**让 CTest 等到 1500 s 超时）。
//   · 把 `_Exit(6)` 删掉 / 改成正常返回 ⇒ 子进程走 93 那条路 ⇒ 父进程同样红。
//
// ★ 为什么是子进程：`stop()` 超时的规定动作就是 `std::_Exit(6)`（设计 §1.6），它会杀掉整个
//   进程 —— 父进程要断言这个退出码，只能再起一个进程。
// ★ 为什么走 `runChild` 而不是 `std::system`：后者在 win32 上依赖 `cmd.exe` 透传退出码，且
//   带非 ASCII 路径时有编码风险；`runChild` 是仓库测试侧起子进程的唯一实现，并自带 timeout 兜底。
// ★ 纯档：注册在 `if(LIFT_BUILD_TESTS)` 里（`cmakeTestTier()` 对该 if 透明）；不碰 GPU /
//   安装树 / LFS；只 spawn 本可执行文件自己。
// ★ 子进程的 5 s 看门狗是**测试侧**超时，不是被测语义：它只保证"变异把 stop() 挂死"能在 5 s 内
//   变成一条可读的退出码差异，而不是一条 CTest 超时（那会被 mutate-check 记成"不可判定"）。
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>

#include "check.h"
#include "runtime/clock.h"
#include "runtime/winmm_timers.h"
#include "support/subprocess.h"

namespace {

constexpr std::uint32_t kProcMain = 0x004D5E40u;
constexpr std::uint32_t kKillSync = 0x0100u;

// 回调永久阻塞的 runner：`stop()` 等它返回 ⇒ 只能走上界。
struct BlockingRunner final : lift::WinmmRunner {
    std::atomic<bool> entered{false};

    bool prepare(std::string*) override { return true; }

    bool run(const lift::WinmmTimerFire&, lift::WinmmRunStats*, std::string*) override {
        entered = true;
        std::unique_lock<std::mutex> lock(mu_);
        cv_.wait(lock, [this] { return released_; });  // 子进程里永远不放
        return true;
    }

private:
    std::mutex mu_;
    std::condition_variable cv_;
    bool released_ = false;
};

constexpr int kExitConfigureFailed = 90;
constexpr int kExitSetEventFailed = 91;
constexpr int kExitCallbackNeverRan = 92;
constexpr int kExitStopDidNotTimeout = 93;

// 子进程：arm 一个定时器 → 等回调真的进来 → `stop()`。期望：50 ms 后 `_Exit(6)`。
int runChildMode() {
    lift::Clock clock;
    BlockingRunner runner;
    lift::WinmmTimerService service({.kill_wait_ms = 2000, .stop_join_ms = 50});
    std::string err;
    if (!service.configure(&runner, &clock, &err)) {
        std::fprintf(stderr, "[winmm-stop-bound/child] configure 失败：%s\n", err.c_str());
        return kExitConfigureFailed;
    }
    // ★ 测试侧看门狗：stop() 若被变异成无界等待，5 s 后以 7 退出（⇒ 父进程 ==6 断言红）。
    std::thread watchdog([] {
        std::this_thread::sleep_for(std::chrono::seconds(5));
        std::fprintf(stderr, "[winmm-stop-bound/child] 看门狗：stop() 5 s 内没有 _Exit(6)\n");
        std::fflush(stderr);
        std::_Exit(7);
    });
    watchdog.detach();

    const std::uint32_t id = service.setEvent(1, 1, kProcMain, 0x1234u, kKillSync);
    if (id == 0) {
        std::fprintf(stderr, "[winmm-stop-bound/child] setEvent 返回 0\n");
        return kExitSetEventFailed;
    }
    bool ran = false;
    for (int i = 0; i < 4000 && !ran; ++i) {
        ran = runner.entered.load();
        if (!ran) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if (!ran) {
        std::fprintf(stderr, "[winmm-stop-bound/child] 回调没有在 4 s 内进来\n");
        return kExitCallbackNeverRan;
    }
    service.stop();  // ★ 期望：50 ms 上界 ⇒ 诊断 + std::_Exit(6)
    std::fprintf(stderr, "[winmm-stop-bound/child] stop() 返回了（本用例要求它超时 _Exit(6)）\n");
    return kExitStopDidNotTimeout;
}

}  // namespace

int main(int argc, char** argv) {
    using namespace lift_test;
    if (argc > 1 && std::strcmp(argv[1], "--child") == 0) return runChildMode();

    g_current_case = "winmm-stop-bound/child-exit-6";
    // ★ CTest 把本 exe 的绝对路径作为 argv[1] 传进来（见 CMakeLists 的 `$<TARGET_FILE:…>`）：
    //   这样不依赖 `argv[0]` / `system()`，跨平台由 `runChild` 统一处理。
    if (argc < 2) {
        LIFT_CHECK(false);  // 注册面错误：没有 self 路径 ⇒ 判不了子进程退出码
        return finish("winmm-stop-bound");
    }
    const std::filesystem::path self(argv[1]);
    ChildOptions opts;
    opts.timeout = std::chrono::milliseconds(30000);  // 看门狗 5 s；这里只是"永不返回"的兜底
    const ChildResult r = runChild(self, {"--child"}, opts);

    LIFT_CHECK(r.started);
    if (!r.started) {
        std::fprintf(stderr, "[winmm-stop-bound] 子进程没起来（%s）\n", pathToUtf8(self).c_str());
        return finish("winmm-stop-bound");
    }
    LIFT_CHECK(!r.timed_out);
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(r.exit_code), 6u);
    if (r.timed_out || r.exit_code != 6) {
        std::fprintf(stderr, "[winmm-stop-bound] exit=%d timed_out=%d\n  stderr:\n%s\n", r.exit_code,
                     r.timed_out ? 1 : 0, r.err.c_str());
    }
    return finish("winmm-stop-bound");
}
