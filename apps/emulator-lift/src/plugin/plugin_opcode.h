// emulator-lift · **插件专用私有脚本 opcode**（POC）—— 注入到引擎 handler 表的**业务层**
//
// ★ 本模块只服务一条 POC 链路（需求单 REQ-01M98EPG7NBC2Q4JPKFHKSC2WB）：
//     scriptlet payload 里的 `0x3F0`（私有段 0x3F0..0x3FF）
//       → 引擎脚本 VM 的 handler 表（`Engine + 0xA509C + 4*opcode`）被打成**宿主挂的桩 EA**
//       → AOT trampoline 把它当普通 shim 调进来（本模块只提供表项 patch + shim 本体）
//       → shim 用宿主 `FontEngine` 把**固定 UTF-8 文本**（含 `龘` U+9F98）画进 `0x1F8` 刚建的纹理
//       → 0x1FB blit 上屏。
//
// ★ 为什么这是"私有 opcode"而不是新 shim 导出：引擎的脚本派发器在 `0x412843` 按
//   `handle = *(Engine + 0xA509C + 4*opcode)` 取 handler（opcode 必须 `< 0x400`）⇒ 只要把
//   一个**游戏语料没用过**的 opcode 的那一格换成注册表发号的桩 EA，guest 就会像调自己的
//   handler 一样 `call edx` 进来。⛔ 不改 BIN、不改 `0x204`、不改引擎任何语义。
//
// ★ 桩 EA **必须**由 `ShimRegistry::addRuntime` 发号（AGENTS §12.8 第 2 条：⛔ 不写字面量）。
//   本头只暴露两个动作，具体状态在 .cpp 里（POC：一台宿主一份，CLI 进程单实例）。
//
// ★ 落点 = `src/plugin/`（业务层）；调用点只有 AOT 臂的两处：`aot_host` 注册、
//   `aot_run` 的块边界 probe。`registerAotShims`（`lift-gen` / 夹具共用的注册序列）**不碰**它。
#pragma once

#include <cstdint>

namespace lift {

class ShimRegistry;
struct X86;

// POC 选 0x3F0：941 个 `dist/views/data/*.BIN.txt` 里 `i3f0` 命中 0；`data/spec/format/opcode-table.json`
// 也没有 0x3F0；且 `0x3F0 < 0x400`（派发器的硬上界）。见 poc-report.md 的扫描命令与读数。
inline constexpr std::uint32_t kPluginTextOpcode = 0x3F0u;
// `handle = *(Engine + 0x000A509C + 4*opcode)`（`.lst` 0x412843 的逐字落点）。
inline constexpr std::uint32_t kPluginOpcodeTableOffset = 0x000A509Cu;

// 在 `ShimRegistry::bind(...)` **之后**登记一次（`addRuntime` 需要桩页已经发号完 IAT）。
// 幂等：重复调用只保留第一次的桩 EA。
void registerPluginTextOpcode(ShimRegistry& shims);

// 主循环块边界调（AOT 臂 `aot_run.cpp` 的 ⑤/⑤' 之后）：惰性把 handler 表那一格 patch 成桩 EA。
// ★ 常态成本 = 一个 `installed` bool；patch 成功后每 4096 个块边界才抽检一次被重填的情况。
void pluginTextOpcodeProbe(X86& cpu);

}  // namespace lift
