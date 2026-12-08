// emulator-lift · 插件私有脚本 opcode **`0x3F2`**（`cmd` 自解析）的宿主 shim（业务层）
//
// ★ 合同 = `docs/03-emulator/utf8-text-bridge-design.md`（唯一真源）：
//     scriptlet payload 的 `0x3F2`（`plugin-op`）
//       → 引擎 handler 表 `Engine + 0xA509C + 4*0x3F2` 被惰性 patch 成 `addRuntime` 发号的桩 EA（S0）
//       → AOT trampoline 把它当普通 shim 调进来（本模块只提供表项 patch + shim 本体）
//       → 本模块按 `cmd` 自己解析该命令的参数（`plugin/plugin_script_operands.*`）
//       → `cmd=0`（draw-text）用宿主 `FontEngine` 把文本**直接写进引擎纹理槽的像素**
//       → 脚本用 `0x1FB` 提交上屏。
//
// ★ 与 `0x3F0` POC 的关系：**两个表项各自独立**。`plugin/plugin_opcode.{h,cpp}` 的 POC 原样保留
//   （固定文本 / 自己的 `pluginTextOpcodeProbe`），本模块只新增 `0x3F2` 的桩 + probe + 绘制。
//   ⛔ 不要让本模块的 probe 覆盖 POC 的表项，⛔ 也不要让 POC 的 probe 覆盖本模块的。
//
// ★ 副作用只有四项（设计 §6 S0–S3）：handler 表项 · 纹理像素 · 纹理内容版本（写过 ≥1 像素才降级）·
//   指令长度槽。⛔ 不碰引擎 `Font` / DC / 字形缓存 / scratch / 绘制项 / 纹理锁。
//
// ★ 产品只有 AOT 臂：真机没有这条 handler；调用点 = `aot_host`（注册）+ `aot_run.cpp`（块边界 probe）。
//   本模块不依赖 `aot/`，只依赖 `core` / `host` / `win32-obj`。
#pragma once

#include <cstdint>

namespace lift {

class ShimRegistry;
struct X86;

// 941 个视图里 `i3f2` 命中 0；`< 0x400`（派发器 `0x412836 cmp eax,400h`）。设计 §8。
inline constexpr std::uint32_t kPluginScriptOpcode = 0x3F2u;

// `0x3F2` 的 **cmd 表**（设计 §2.1 的"本轮静态表 = 只装 cmd=0"）。`argc` **含 cmd 本身**；
// 长度 = `1 + 2*argc` dwords（4 B opcode + 8 B/操作数）。handler 必须与汇编器
// （`tools/plugin-bins.mjs` 的 `cmd → argc / 参数种类` 表）**逐项一致**：本表是它的镜像，⛔ 不另立真源。
struct PluginScriptCommand {
    std::uint32_t cmd;
    std::uint32_t argc;  // 含 cmd
    const char* name;
};
inline constexpr PluginScriptCommand kPluginScriptCommands[] = {
    {0u, 10u, "draw-text"},
};

// 在 `ShimRegistry::bind(...)` **之后**登记一次（`addRuntime` 需要桩页已经发号）。
// 幂等：重复调用只保留第一次的桩 EA。⛔ 桩 EA 不写字面量（AGENTS §12.8 第 2 条）。
void registerPluginScriptOpcode(ShimRegistry& shims);

// 主循环块边界调（AOT 臂 `aot_run.cpp`，在 `pluginTextOpcodeProbe` **之后**）：
// 惰性把 `Engine + 0xA509C + 4*0x3F2` patch 成桩 EA；之后**每块边界**读一次并比较（S0：被重填即重写 + 计数）。
void pluginScriptOpcodeProbe(X86& cpu);

}  // namespace lift
