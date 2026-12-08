// emulator-lift · AOT · fork 原型（P1）的宿主 shim
//
// ★ 这是 `aot/fork.txt` 的 `shim=lift_fork_probe` 的实现：一个**只记一行**的宿主函数，
//   被副本里被替换的那个块调用（IR：`call i32 @lift_fork_probe(ptr %st, ptr %mem, i32 块首 EA)`）。
//
// ⛔ 它不是第三个语义实现（`AGENTS.md` §12.8 第 1 条）：它不执行任何 guest 指令、不改 guest 状态、
//   不查字体 / 不碰纹理 —— 只做"被调用过"的观测，然后把控制交回原块尾的后继（后继由 IR 自己的
//   `br` / `ret i32` 完成，见 `GenBlock::replace_shim` 的头注）。
// ⛔ 返回值**被 IR 忽略**：契约是"调用本身有意义"，不是"用返回值选下一块"。
//
// ★ 默认档只打**一次**（"有没有走到副本"这个事实一次就够）：周期 / 每帧输出会污染读数
//   （`AGENTS.md` §12.8 第 3 条）。计数另有 `lift_fork_probe_hits()` 供诊断 / 测试读。
#include "aot/lift_fork.h"

#include <atomic>
#include <cstdio>

namespace {

std::atomic<std::uint64_t> g_hits{0};
std::atomic<bool> g_reported{false};

}  // namespace

extern "C" std::uint32_t lift_fork_probe(void* st, std::uint8_t* mem, std::uint32_t block_ea) {
    (void)st;   // 契约：shim 可以读写 guest 状态，但这条原型不碰
    (void)mem;
    ++g_hits;
    // 一次性输出（不是周期性输出）：出问题时这是唯一的"副本真的被执行过"的消息面。
    if (!g_reported.exchange(true)) {
        std::fprintf(stderr,
                     "[fork] clone block replacement executed: block=0x%08X shim=lift_fork_probe"
                     " (one-shot readout; counted in lift_fork_probe_hits)\n",
                     block_ea);
        std::fflush(stderr);
    }
    return 0;
}

extern "C" std::uint64_t lift_fork_probe_hits() { return g_hits.load(); }
