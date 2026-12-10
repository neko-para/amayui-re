// emulator-lift · **宿主语义钩子的判定点 EA**（唯一一份；`lift-gen` 与 AOT 执行臂共用）
//
// ★ 为什么单独一个头：这两个常量有两类消费者，而它们的依赖面必须保持最小 ——
//   · IR 发射器（`gen/lift_gen_emit.cpp` + `aot/host_hook.cpp`）：在**固定 EA 的块入口**注入
//     `call void @lift_host_hook(<id>, ptr %cpu)`，判定本体在 `host_hook.cpp`（⛔ 不在宿主块边界）；
//   · 构建期生成器（`lift-gen`）：S7 之后控制流在生成代码里**不再逐函数回派发器**
//     ⇒ 若某个钩子 EA 落在一条纯生成代码的路径中间，它就再也见不到 trampoline ⇒
//     **`--skip-logo` / recovery 绕过会静默失效**（那会改变 300/3000 帧的读数与 boot 路径）。
//   生成器把这两个 EA 当作"**必须留在派发边界**"的检查点（`GenStructure::hook_eas`）：
//   指向它们的静态边一律发 `ret i32 <EA>`（一次派发），⛔ 不合并进同一段生成代码。
//   ⚠ 这不是"按 EA 特判语义"：钩子本来就是宿主侧的 EA 键控检查点（与解释器同一口径），
//     这里只是保证它在 S7 之下仍然**看得见**。
#pragma once

#include <cstdint>

namespace lift {
namespace aot {

// `--skip-logo` 的钩子点 = `0x004BAA33` —— `call sub_415640` 的 **resume EA**
// （生成器把每条 call 的下一条 EA 加进入口集 ⇒ 它在派发表里）。
// ⚠ **不能**照抄解释器的 `0x004BAA37`：那只是同一函数内部的块（`bb_4BAA37` 由
// `bb_4BAA33` 的 `jmp short` 直接并入），派发表里**没有**它 ⇒ 挂那里永不命中。
// 两点之间只有一条 `jmp short`（无语义）⇒ 在这里写那一格与解释器在 `0x4BAA37` 写等价，
// 且同样发生在 `0x004BAA3A` 的 `mov ds:dword_55E1BC, eax`（指针发布）**之前**。
constexpr std::uint32_t kSkipLogoHookEa = 0x004BAA33u;

// recovery 的"绕过"判定点（**默认绕过、没有开关**，恒开）：到达这个 EA 时把 EAX 置 0（每轮一次）。
//   实现 = `aot/host_hook.cpp` 的 `lift_host_hook(0, cpu)`（IR 在 `bb_4BA718` 块入口注入）。
//   S7 之下同样必须留在派发边界（见文件头）。
constexpr std::uint32_t kRecoveryCheckEa = 0x004BA718u;

// 生成器 / 执行臂共用的检查点集合（升序；⛔ 不要只改一处）。
constexpr std::uint32_t kHostHookEas[] = {kRecoveryCheckEa, kSkipLogoHookEa};

// =========================================================================================
// ★ 脚本 VM 的 **3 个派发点**（`call eax` / `call edx`）—— 每条脚本指令都经过其中一个。
//   出处：`runtime/engine_marker.h` 的头注（派发表 `[esi+eax*4+0A509Ch]` 的 3 个消费点）。
//
//   生成器在这 3 个站点**注入** `call void @lift_instr_hook(ptr %cpu)`：
//   · 这是"在特定脚本指令执行前拿到控制权"的**唯一**入口（诊断 / 将来的位置钩子）；
//   · ⛔ **不要**改成在 `lift_dyn` 里用 `[esp]` 回溯返回地址来判定 —— 那是 hack：
//     每次间接跳转（≈54.8k/帧）都要读一次栈 + 比 3 个常量，而且"我是谁"靠猜。
//     注入之后只有脚本派发（每条脚本指令一次）付这一次直接调用。
//   · 3 个 EA 是 `call` 本身（不是它的下一条）：AOT 在 `emitCall` 里按 `in.ea` 命中。
// =========================================================================================
constexpr std::uint32_t kScriptDispatchEas[] = {0x00411A6Fu, 0x0041284Au, 0x0041346Bu};

constexpr bool isScriptDispatchEa(std::uint32_t ea) {
    for (const std::uint32_t e : kScriptDispatchEas) {
        if (e == ea) return true;
    }
    return false;
}

}  // namespace aot
}  // namespace lift
