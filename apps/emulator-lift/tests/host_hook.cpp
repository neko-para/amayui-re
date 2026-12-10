// emulator-lift · **skip-logo / recovery 的宿主语义钩子**（`aot/host_hook.*`）—— pure 夹具
//
// ★ 判据（红了意味着什么）：
//   ① `host-hook/recovery-once`：`lift_host_hook(0, cpu)` 第一次把 EAX 置 0 并记下 `prior`；
//      第二次**不再改** EAX / 不覆盖 `prior`。红了 = recovery 变成每块都写（boot 路径被反复改写）
//      或 `prior` 读数被第二次覆盖（收口行不可信）。
//   ② `host-hook/skip-logo-flag-off`：`skip_logo_on == false` ⇒ id 1 **不写**字段、连 `checked` 都不置。
//      红了 = 没给 `--skip-logo` 也改了 guest 内存（最严重：静默改游戏语义）。
//   ③ `host-hook/skip-logo-on`：flag 开 ⇒ 第一次写 0 + 记 `prior` / `object`，第二次 no-op。
//      红了 = `--skip-logo` 不生效（或每块都重写）。
//   ④ `host-hook/skip-logo-unwritable`：`object == 0` / 字段所在页未提交 ⇒ `checked` 但**不写**、
//      `applied == false`（走 stderr 警告）。红了 = 越界 / 空指针写入。
//   ⑤ `host-hook/reset`：`resetHostHookState()` 把一轮 latch 全部清回初值（同一台宿主可跑多轮）。
//      红了 = 第二轮静默"假装已经命中过"。
//   ⑥ `host-hook/prior-warn`：`prior != 1` 时**仍写 0**，且 stderr 有 `初值不是 1` 的告警。
//      红了 = 异常分支被静默吞掉（钩子 / 字段漂了却没人看见）。
//
// ★ 夹具形状：一块假 `GuestMemory`（只提交 `[0x00400000, 0x00480000)`）+ 只填了 `mem` 的 `X86`
//   + 直接调 `lift_host_hook` —— ⛔ 不需要 AOT、不需要游戏安装 / LFS（顶层无条件注册 ⇒ pure 档）。
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "aot/host_hook.h"
#include "check.h"
#include "core/log.h"
#include "core/memory.h"
#include "core/x86.h"

#if defined(_WIN32)
#include <io.h>
#define LIFT_HOOK_DUP _dup
#define LIFT_HOOK_DUP2 _dup2
#define LIFT_HOOK_CLOSE _close
#define LIFT_HOOK_FILENO _fileno
#else
#include <unistd.h>
#define LIFT_HOOK_DUP ::dup
#define LIFT_HOOK_DUP2 ::dup2
#define LIFT_HOOK_CLOSE ::close
#define LIFT_HOOK_FILENO ::fileno
#endif

namespace {

namespace L = lift;

// 被钩子改写的对象：字段 = `T_Command + 0x5EB5C`，所以提交区间必须覆盖 `kObject + 0x5EB5C`。
constexpr std::uint32_t kObject = 0x00400000u;
constexpr std::uint32_t kObjectSpan = 0x00080000u;  // [0x400000, 0x480000)
constexpr std::uint32_t kUncommittedObject = 0x00600000u;  // 落在提交区间之外

constexpr std::uint32_t fieldEa(std::uint32_t object) {
    return object + L::aot::kSkipLogoFieldOffset;
}

// 把 fd 2 临时接到一个临时文件上，跑完读回；用来断言 stderr 的告警文本。
std::string captureStderr(void (*fn)(void*), void* user) {
    std::fflush(stderr);
    std::FILE* tmp = std::tmpfile();
    if (tmp == nullptr) return std::string();
    const int err_fd = LIFT_HOOK_FILENO(stderr);
    const int tmp_fd = LIFT_HOOK_FILENO(tmp);
    const int saved = LIFT_HOOK_DUP(err_fd);
    if (saved < 0 || LIFT_HOOK_DUP2(tmp_fd, err_fd) < 0) {
        if (saved >= 0) LIFT_HOOK_CLOSE(saved);
        std::fclose(tmp);
        return std::string();
    }
    fn(user);
    std::fflush(stderr);
    LIFT_HOOK_DUP2(saved, err_fd);
    LIFT_HOOK_CLOSE(saved);
    std::fseek(tmp, 0, SEEK_SET);
    std::string out;
    char buf[512];
    std::size_t n = 0;
    while ((n = std::fread(buf, 1, sizeof(buf), tmp)) > 0) out.append(buf, n);
    std::fclose(tmp);
    return out;
}

// ---- ① recovery：只应用一次 ----
void caseRecoveryOnce(L::GuestMemory& mem) {
    lift_test::g_current_case = "host-hook/recovery-once";
    L::aot::resetHostHookState(false);
    L::X86 cpu;
    cpu.mem = &mem;

    cpu.eax() = 0xDEADBEEFu;
    lift_host_hook(L::aot::kHostHookRecovery, &cpu);
    L::aot::HostHookState& st = L::aot::hostHookState();
    LIFT_CHECK_EQ_U32(cpu.eax(), 0u);
    LIFT_CHECK(st.recovery_checked);
    LIFT_CHECK(st.recovery_applied);
    LIFT_CHECK_EQ_U32(st.recovery_prior_eax, 0xDEADBEEFu);

    // 第二次：EAX 原样不动、prior 不被覆盖。
    cpu.eax() = 0x12345678u;
    lift_host_hook(L::aot::kHostHookRecovery, &cpu);
    LIFT_CHECK_EQ_U32(cpu.eax(), 0x12345678u);
    LIFT_CHECK_EQ_U32(st.recovery_prior_eax, 0xDEADBEEFu);
}

// ---- ② skip-logo：flag 关 ⇒ 一个字节都不写 ----
void caseSkipLogoFlagOff(L::GuestMemory& mem) {
    lift_test::g_current_case = "host-hook/skip-logo-flag-off";
    L::aot::resetHostHookState(false);
    L::X86 cpu;
    cpu.mem = &mem;
    mem.wr32(fieldEa(kObject), 1u);
    cpu.eax() = kObject;

    lift_host_hook(L::aot::kHostHookSkipLogo, &cpu);
    L::aot::HostHookState& st = L::aot::hostHookState();
    LIFT_CHECK_EQ_U32(mem.rd32(fieldEa(kObject)), 1u);
    LIFT_CHECK(!st.skip_logo_checked);
    LIFT_CHECK(!st.skip_logo_applied);
}

// ---- ③ skip-logo：flag 开 ⇒ 写 0 + 记 prior，只写一次 ----
void caseSkipLogoOn(L::GuestMemory& mem) {
    lift_test::g_current_case = "host-hook/skip-logo-on";
    L::aot::resetHostHookState(true);
    L::X86 cpu;
    cpu.mem = &mem;
    mem.wr32(fieldEa(kObject), 1u);
    cpu.eax() = kObject;

    lift_host_hook(L::aot::kHostHookSkipLogo, &cpu);
    L::aot::HostHookState& st = L::aot::hostHookState();
    LIFT_CHECK(st.skip_logo_checked);
    LIFT_CHECK(st.skip_logo_applied);
    LIFT_CHECK_EQ_U32(st.skip_logo_object, kObject);
    LIFT_CHECK_EQ_U32(st.skip_logo_prior_value, 1u);
    LIFT_CHECK_EQ_U32(st.skip_logo_prior_anomalies, 0u);
    LIFT_CHECK_EQ_U32(mem.rd32(fieldEa(kObject)), 0u);

    // 第二次：把字段摆回 1，命中已被 latch 挡住 ⇒ 不再写。
    mem.wr32(fieldEa(kObject), 1u);
    lift_host_hook(L::aot::kHostHookSkipLogo, &cpu);
    LIFT_CHECK_EQ_U32(mem.rd32(fieldEa(kObject)), 1u);
    LIFT_CHECK_EQ_U32(st.skip_logo_prior_value, 1u);
}

// ---- ④ object == 0 / 未提交 ⇒ 命中但不写 ----
void caseSkipLogoUnwritable(L::GuestMemory& mem) {
    lift_test::g_current_case = "host-hook/skip-logo-unwritable";
    L::X86 cpu;
    cpu.mem = &mem;

    // ④a：object == 0。
    L::aot::resetHostHookState(true);
    cpu.eax() = 0u;
    lift_host_hook(L::aot::kHostHookSkipLogo, &cpu);
    L::aot::HostHookState& st = L::aot::hostHookState();
    LIFT_CHECK(st.skip_logo_checked);
    LIFT_CHECK(!st.skip_logo_applied);
    LIFT_CHECK_EQ_U32(st.skip_logo_object, 0u);

    // ④b：字段所在页未提交 ⇒ 不写（读回会 fault，所以只判 latch / 目标值不被采信）。
    L::aot::resetHostHookState(true);
    cpu.eax() = kUncommittedObject;
    lift_host_hook(L::aot::kHostHookSkipLogo, &cpu);
    LIFT_CHECK(st.skip_logo_checked);
    LIFT_CHECK(!st.skip_logo_applied);
    LIFT_CHECK_EQ_U32(st.skip_logo_object, kUncommittedObject);
    LIFT_CHECK_EQ_U32(st.skip_logo_prior_value, 0u);
    LIFT_CHECK(!mem.committed(fieldEa(kUncommittedObject), 4u));
}

// ---- ⑤ reset 把一轮 latch 全部清回 ----
void caseReset(L::GuestMemory& mem) {
    lift_test::g_current_case = "host-hook/reset";
    L::X86 cpu;
    cpu.mem = &mem;
    mem.wr32(fieldEa(kObject), 1u);

    L::aot::HostHookState& st = L::aot::hostHookState();
    L::aot::resetHostHookState(true);
    cpu.eax() = kObject;
    lift_host_hook(L::aot::kHostHookSkipLogo, &cpu);
    LIFT_CHECK(st.skip_logo_applied);
    cpu.eax() = 0x99999999u;
    lift_host_hook(L::aot::kHostHookRecovery, &cpu);
    LIFT_CHECK(st.recovery_applied);

    // 按轮重置（同一台宿主第二轮）：开关也由参数决定。
    L::aot::resetHostHookState(false);
    LIFT_CHECK(!st.skip_logo_on);
    LIFT_CHECK(!st.skip_logo_checked);
    LIFT_CHECK(!st.skip_logo_applied);
    LIFT_CHECK_EQ_U32(st.skip_logo_object, 0u);
    LIFT_CHECK_EQ_U32(st.skip_logo_prior_value, 0u);
    LIFT_CHECK_EQ_U32(st.skip_logo_prior_anomalies, 0u);
    LIFT_CHECK(!st.recovery_checked);
    LIFT_CHECK(!st.recovery_applied);
    LIFT_CHECK_EQ_U32(st.recovery_prior_eax, 0u);
}

// ---- ⑥ prior != 1 ⇒ 仍写 0，但 stderr 有一条告警 ----
void runPriorWarn(void* user) {
    L::X86* cpu = static_cast<L::X86*>(user);
    lift_host_hook(L::aot::kHostHookSkipLogo, cpu);
}

void casePriorWarn(L::GuestMemory& mem) {
    lift_test::g_current_case = "host-hook/prior-warn";
    L::aot::resetHostHookState(true);
    L::X86 cpu;
    cpu.mem = &mem;
    mem.wr32(fieldEa(kObject), 7u);  // 初值不是 1
    cpu.eax() = kObject;

    const std::string err = captureStderr(&runPriorWarn, &cpu);
    L::aot::HostHookState& st = L::aot::hostHookState();
    LIFT_CHECK(st.skip_logo_applied);
    LIFT_CHECK_EQ_U32(st.skip_logo_prior_value, 7u);
    LIFT_CHECK_EQ_U32(st.skip_logo_prior_anomalies, 1u);
    LIFT_CHECK_EQ_U32(mem.rd32(fieldEa(kObject)), 0u);
    LIFT_CHECK(err.find("初值不是 1") != std::string::npos);
}

}  // namespace

int main() {
    // 缺省 warn 档 ⇒ 不产 Info 的 `[skip-logo] hit …` 行（本夹具不判 stdout）。
    lift::logConfig().level = lift::LogLevel::Warn;

    // 一块假 guest 内存：只提交对象所在的那一段（`kObject + 0x5EB5C` 落在里面，
    // `kUncommittedObject` 落在外面 ⇒ ④b 的"未提交"是**真的**未提交）。
    L::GuestMemory mem;
    if (!mem.reserve()) {
        std::fprintf(stderr, "GuestMemory 预留失败：%s\n", mem.lastError());
        return 1;
    }
    if (!mem.commitZeroed(kObject, kObjectSpan, L::RegionKind::Heap, "host-hook-fixture")) {
        std::fprintf(stderr, "GuestMemory 提交失败\n");
        return 1;
    }

    caseRecoveryOnce(mem);
    caseSkipLogoFlagOff(mem);
    caseSkipLogoOn(mem);
    caseSkipLogoUnwritable(mem);
    caseReset(mem);
    casePriorWarn(mem);
    return lift_test::finish("host-hook");
}
