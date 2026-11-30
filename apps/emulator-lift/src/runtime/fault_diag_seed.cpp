// emulator-lift · guest fault 追加现场的**线程级种子**（`HostFaultRegs` / `fault_ea`）
//
// ★ 为什么单独一个 TU、而且落在 `emulator-lift-core`：
//   写种子的是 `memory.cpp`（平台 handler），而 `memory.cpp` 属于 **core**（构建期工具
//   `emulator-lift-gen` 的默认档闭包里）。采集 / 格式化（`fault_diag.cpp`）依赖
//   `engine_marker`（runtime）⇒ 不能塞进 core。把"只存几个 POD"的这半拆开，core 就能
//   在没有 runtime 的情况下链接通过，同时种子的**唯一一份**定义仍在（⛔ 不做两份 thread_local）。
//
// ★ 本文件不读 guest / 不分配 / 不打输出：只有 `thread_local` 赋值与拷贝。
#include "runtime/fault_diag.h"

namespace lift {
namespace {

// 每线程一份：平台 handler 在 fault 前一刻写，fault 钩子在同一个线程读（音频 feeder 也是）。
thread_local FaultDiagSeed g_seed{};

}  // namespace

void noteHostFaultRegs(const HostFaultRegs& regs) { g_seed.host = regs; }

void noteFaultDiagEa(std::uint32_t ea) {
    g_seed.fault_ea_known = true;
    g_seed.fault_ea = ea;
}

const FaultDiagSeed& currentFaultDiagSeed() { return g_seed; }

}  // namespace lift
