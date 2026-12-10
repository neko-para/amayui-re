// emulator-lift · **宿主语义钩子**（skip-logo / recovery）实现 —— 唯一的 `extern "C"` 定义点
//
// ★ 语义来源 = 原 `aot_run.cpp` 块边界上的一次性 latch（逐字搬过来，⛔ 不改判定 / 日志文本）：
//   · recovery（id 0，恒开）：第一次命中 `kRecoveryCheckEa` 时把 EAX 置 0（`sub_454730` 的
//     "`$$AGE.TMP` 能打开吗" ⇒ 0 = 上次正常结束 ⇒ 永不到 MessageBoxA）。只应用一次。
//   · skip-logo（id 1，仅 `skip_logo_on`）：第一次命中 `kSkipLogoHookEa` 时读 EAX（`T_Command`
//     指针），若 `object != 0 && committed(object + 0x5EB5C, 4)` 则把 `+0x5EB5C` 写成 0。
//
// ★ 注入时刻 = 块入口、第一条 guest 指令之前（`lift_gen_emit.cpp` 的 `emitHostHookCall`）：
//   `%st`（`cpu.r[]`）就是那一刻的寄存器现场，`cpu.mem` 就是 guest 内存 ⇒ 与旧边界"`fn` 之前、
//   同一份 `cpu_` 现场"逐位等价；⛔ 不改 eip / 其他寄存器。
#include "aot/host_hook.h"

#include <cassert>
#include <cstdio>

#include "core/aot_hook_ea.h"  // `kSkipLogoHookEa`（日志文本里点名；唯一一份常量）
#include "core/log.h"          // `--log-level info` 的 Info 门（与旧边界上的那一道逐字相同）
#include "core/x86.h"

namespace lift {
namespace aot {
namespace {

thread_local HostHookState g_state;

}  // namespace

HostHookState& hostHookState() { return g_state; }

void resetHostHookState(bool skip_logo) {
    g_state = HostHookState{};
    g_state.skip_logo_on = skip_logo;
}

}  // namespace aot
}  // namespace lift

extern "C" void lift_host_hook(int id, void* cpu_ptr) {
    assert(cpu_ptr != nullptr);
    lift::X86& cpu = *static_cast<lift::X86*>(cpu_ptr);
    lift::aot::HostHookState& st = lift::aot::hostHookState();

    if (id == lift::aot::kHostHookRecovery) {
        // ---- recovery（恒开、只应用一次）----
        if (st.recovery_checked) return;
        st.recovery_checked = true;
        st.recovery_prior_eax = cpu.eax();
        cpu.eax() = 0;
        st.recovery_applied = true;
        return;
    }
    if (id == lift::aot::kHostHookSkipLogo) {
        // ---- skip-logo（仅 flag 开、只应用一次）----
        //   ★ flag 关时**连 checked 都不置**（与旧边界 "`skip_logo_ && !checked`" 逐条相同）。
        if (!st.skip_logo_on || st.skip_logo_checked) return;
        st.skip_logo_checked = true;
        const std::uint32_t object = cpu.eax();
        st.skip_logo_object = object;
        assert(cpu.mem != nullptr);
        if (object != 0 &&
            cpu.mem->committed(object + lift::aot::kSkipLogoFieldOffset, 4)) {
            st.skip_logo_prior_value = cpu.mem->rd32(object + lift::aot::kSkipLogoFieldOffset);
            cpu.mem->wr32(object + lift::aot::kSkipLogoFieldOffset, 0);
            st.skip_logo_applied = true;
            // ★ latch 命中读数（A 的判据就是这一行）：命中 EA / 写入的 guest EA / 写入的值。
            //   ★ 开发者读数 ⇒ 只给 `--log-level info`（默认档只留出错 / 警告；收口的
            //     `skip-logo : applied …` 在同一道门里）。
            if (lift::logConfig().level >= lift::LogLevel::Info) {
                std::printf("[skip-logo] hit @ %08X：T_Command=0x%08X ⇒ 写 [0x%08X] = 0（写前 %u）\n",
                            lift::aot::kSkipLogoHookEa, object,
                            object + lift::aot::kSkipLogoFieldOffset, st.skip_logo_prior_value);
            }
            if (st.skip_logo_prior_value != 1) {
                ++st.skip_logo_prior_anomalies;
                std::fprintf(stderr,
                             "[skip-logo] ⚠ 初值不是 1（读到 %u）：写 0 仍执行，但钩子/字段可能已漂\n",
                             st.skip_logo_prior_value);
            }
        } else {
            std::fprintf(stderr,
                         "[skip-logo] 钩子 @ %08X 命中，但对象指针 0x%08X 不可写（+0x%05X）⇒ 未应用\n",
                         lift::aot::kSkipLogoHookEa, object, lift::aot::kSkipLogoFieldOffset);
        }
        return;
    }
    assert(false && "lift_host_hook: unknown id (only 0/1 are emitted)");
}
