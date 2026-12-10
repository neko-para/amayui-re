// emulator-lift · **宿主语义钩子**（skip-logo / recovery）—— 固定 EA 的 IR 注入点
//
// ★ 为什么有它：这两个钩子本来是**块边界**上的一次性 latch（`aot_run.cpp` 的派发循环里按
//   `ea == <EA>` 判定）。块边界只该有 guest 路由 + profile（记录项 3 的"边界纯度"）⇒ 判定
//   搬到**固定 EA 的块入口**：生成器在 `bb_<EA>:` 的第一条 guest 指令之前发
//   `call void @lift_host_hook(i32 <id>, ptr %cpu)`（`lift_gen_emit.cpp` 的 `emitHostHookCall`）。
//   ⇒ 语义与"`fn` 之前、同一份 `cpu_` 现场"**逐位等价**：`%st` 与 `cpu` 是同一块内存，
//     helper 读写的就是那一刻的寄存器 / guest 内存；⛔ 不改 eip / 其他寄存器。
//
// ★ 为什么状态在 `thread_local` 而不是 `AotHost` 成员：钩子调用发生在 generated code 里，
//   那里只有 `%cpu` 一个指针；把状态挂回 `AotHost` 就得让 helper 反向认识宿主类型（重依赖）。
//   `AotHost::run` 开头调 `resetHostHookState(opts.skip_logo)` 按轮重置 —— 与旧成员字段同一条
//   "按轮"纪律（同一台宿主可以跑多轮）。
//
// ★ 判定点 EA 的唯一一份是 `core/aot_hook_ea.h` 的 `kRecoveryCheckEa` / `kSkipLogoHookEa`
//   （生成器与执行臂共用）。本头只提供 id 与状态/字段常量。
#ifndef LIFT_AOT_HOST_HOOK_H
#define LIFT_AOT_HOST_HOOK_H

#include <cstdint>

namespace lift {
namespace aot {

// `lift_host_hook(id, cpu)` 的 id 值域（与 `GenStructure::host_hook_eas` 的取值一致）。
// ★ 顺序与 `kHostHookEas[]` 一致：0 = recovery（`kRecoveryCheckEa`）、1 = skip-logo（`kSkipLogoHookEa`）。
constexpr int kHostHookRecovery = 0;
constexpr int kHostHookSkipLogo = 1;

// ★ `--skip-logo` 的字段：`T_Command + 0x5EB5C`（1 = 显示 logo）。唯一一份。
constexpr std::uint32_t kSkipLogoFieldOffset = 0x0005EB5Cu;

// 一轮 run 的钩子状态（`thread_local` 单例；`resetHostHookState()` 按轮清）。
struct HostHookState {
    // `--skip-logo` 是否开启（recovery 恒开、没有开关）。
    bool skip_logo_on = false;
    // recovery：只应用一次；`prior` 是写 0 之前的 EAX（读数用）。
    bool recovery_checked = false;
    bool recovery_applied = false;
    std::uint32_t recovery_prior_eax = 0;
    // skip-logo：只应用一次；`object` = 命中时的 EAX（`T_Command` 指针），
    // `prior` = 写 0 之前 `+0x5EB5C` 的读数。
    bool skip_logo_checked = false;
    bool skip_logo_applied = false;
    std::uint32_t skip_logo_object = 0;
    std::uint32_t skip_logo_prior_value = 0;
    // "初值不是 1" 的告警次数（stderr 照旧逐字打；这个计数只给纯夹具断言"走没走到那条分支"）。
    std::uint32_t skip_logo_prior_anomalies = 0;
};

// 本线程的一轮状态（唯一实例）。
HostHookState& hostHookState();

// `AotHost::run` 开头调用：清全部 latch，并把 `--skip-logo` 开关写下（recovery 恒开）。
void resetHostHookState(bool skip_logo);

}  // namespace aot
}  // namespace lift

// ★ generated code 的调用面（`.ll` 里 `declare void @lift_host_hook(i32, ptr)`；**无属性** ——
//   它经 `cpu->mem` 读写 guest 内存，与 `lift_plugin_opcode_init` 同一条理由）。
//   前置条件：`cpu != nullptr` 且 `cpu->mem` 已装配（与 `lift_abi.h` 的文件头同一组）。
extern "C" void lift_host_hook(int id, void* cpu);

#endif  // LIFT_AOT_HOST_HOOK_H
