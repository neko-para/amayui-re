// emulator-lift · **逐 AGE 脚本指令 profile**（`--age-profile <csv>`；opt-in，缺省关）
//
// ★ 与 `--profile`（AOT 派发采样）、`--plugin-profile`（插件回调）、`--profile-slow-frames`
//   （慢帧 shim 分桶）**都不是一回事**：本模块数的是 **AGE 脚本指令**（脚本 opcode 的 VM 派发），
//   ⛔ 不是 x86 指令、⛔ 不是 shim、⛔ 不是插件回调。
//
// ★ 唯一取数入口 = `lift_instr_hook`（AOT 在 3 个脚本派发点注入，见 `aot/aot_hook_ea.h` 的
//   `kScriptDispatchEas`）⇒ 每条脚本指令执行前**恰好一次**。⛔ 不采样（计数必须精确）、
//   ⛔ 不用 1024 条 `ctx.at({opcode})`、⛔ 不为任何 EA / 脚本 / opcode 开特判。
//
// ★ 时间归属口径（唯一一份；`design.md` 抄这里）：
//   · 一条指令的耗时 = 从**上一条**指令的 hook 到**这一条**指令的 hook 的墙钟差，归给**上一条**
//     （它包含上一条的 handler + VM 推进 + 它触发的 shim；也包含上一拍 hook 自己的记账尾巴 ——
//     见 `design.md` 的"已知偏差"）。
//   · 帧边界（`logPresentedFrames`）处：上一条指令 → Present 之间 / Present → 下一条指令之间的
//     区间**丢弃**，计入该帧的 `residual_ns`（⛔ 不摊给任何 opcode）。Present 与帧间空档同理。
//   · `residual_ns = frame_wall_ns − attributed_ns`（可为负：两把时钟 / 放弃的边界区间都算进去）。
//
// ★ 热路径成本：关档时 `lift_instr_hook` 只多一次 relaxed atomic load；开档时每脚本指令
//   一次取时 + 一次 guest 帧身份读（body/pc/id + opcode）+ 一次哈希表更新。
//
// ★ 输出：CSV（`kind=frame|opcode|total` 三类行；`#` 开头是注释 / 汇总）。字段见 `design.md`。
//   ⛔ 默认档不打任何行、不建任何文件。
#pragma once

#include <cstdint>
#include <string>

namespace lift {

struct X86;

/** 热路径闸门（`lift_instr_hook` 每拍读一次 relaxed atomic）。缺省 false。 */
bool ageInsnProfileActive();

/**
 * 开档：打开 `path` 写表头、校准取时税、把闸门置 true。**只允许一次**（重复调用先按收档处理）。
 * `now_ms` / `insns` = run 起点（与 `--profile-slow-frames` 的 `begin()` 同一条口径：
 * 第一帧的墙钟 = 从这一刻到第一帧 Present，`t_ms` 是 `aot::profileProcessMs()` 的读数）。
 * 失败 ⇒ false + `*err`（`open_failed` / `already_on` / `empty_path`）。
 * `min_frame_ms == 0` ⇒ 所有帧都输出；`> 0` ⇒ 只输出 wall_ms ≥ 该值的帧（计数仍然精确：
 * 被过滤的帧的 dispatch 数进全局账，只是不落逐 opcode 行）。
 */
bool ageInsnProfileBegin(const std::string& path, std::uint64_t min_frame_ms, double now_ms,
                         std::uint64_t insns, std::string* err);

/** 每条脚本指令派发前一次（**唯一调用方** = `lift_instr_hook`）。开档前 / 收档后不调用。 */
void ageInsnProfileTick(X86& cpu);

/**
 * 帧边界（Present 之后；`logPresentedFrames` 每检测到新帧调一次）。
 * `now_ms` = `aot::profileProcessMs()` 的读数（与 `frame-ms:` / `--profile-slow-frames` 同一把尺），
 * `insns` = 当时的 `cpu_.insns`（累计值）。开档前 / 收档后是 no-op。
 */
void ageInsnProfileFrame(std::uint64_t frame, double now_ms, std::uint64_t insns);

/**
 * 收档：把最后一段（最后一帧 Present 之后执行的脚本指令）作为 `partial=1` 的一帧落盘，
 * 写 `# summary` 块，关文件，并在 stdout 打**一行**一次性读数。开档前是 no-op。
 */
void ageInsnProfileFinish(double now_ms, std::uint64_t insns);

}  // namespace lift
