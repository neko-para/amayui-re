// emulator-lift · 插件私有脚本 opcode **`0x3F2`**（`cmd` 自解析）的宿主 shim（业务层）
//
// ★ 合同 = `docs/03-emulator/utf8-text-bridge-design.md`（唯一真源）：
//     scriptlet payload 的 `0x3F2`（`plugin-op`）
//       → 引擎 handler 表 `Engine + 0xA509C + 4*0x3F2` 被换成 `addRuntime` 发号的桩 EA
//       → AOT trampoline 把它当普通 shim 调进来（本模块提供 shim 本体 + 一次性安装入口）
//       → 本模块按 `cmd` 自己解析该命令的参数（`plugin/plugin_script_operands.*`）
//       → `cmd=0`（draw-text）用宿主 `FontEngine` 把文本**直接写进引擎纹理槽的像素**
//       → 脚本用 `0x1FB` 提交上屏。
//
// ★ 表项**什么时候**被写（2026-12-09 用户裁决；设计 `.tmp/plugin-profile/design-opcode-probe.md`）：
//   不再是"每块边界探测一次"，而是**初始化期由 IR 生成注入的一次性调用点** ——
//   `lift-gen` 在 `0x4BB412`（`0x4BB40D call sub_417800` 的 resume EA，即"整张 handler 表被重填"
//   **之后**）的块入口发一条 `call void @lift_plugin_opcode_init(ptr %cpu)`；运行期该函数只执行一次。
//   ⇒ 派发路径**不付**任何插件调用、不读 guest 内存；装前值 `old` 与失败面由本模块一次性报告。
//   见 `core/plugin_opcode_ea.h`（EA 锚与"为什么必须在重填之后"）。
//
// ★ 本模块不依赖 `aot/`：只依赖 `core` / `host` / `win32-obj`。`extern "C"` 入口给生成物直接 call。
//
// ★ 副作用只有四项（设计 §6 S0–S3）：handler 表项 · 纹理像素 · 纹理内容版本（写过 ≥1 像素才降级）·
//   指令长度槽。⛔ 不碰引擎 `Font` / DC / 字形缓存 / scratch / 绘制项 / 纹理锁。
#pragma once

#include <cstdint>

#include "host/font_face.h"  // FontFace（零依赖头）

namespace lift {

class ShimRegistry;
struct X86;

// 941 个视图里 `i3f2` 命中 0；`< 0x400`（派发器 `0x412836 cmp eax,400h`）。设计 §8。
inline constexpr std::uint32_t kPluginScriptOpcode = 0x3F2u;

// `handle = *(Engine + 0x000A509C + 4*opcode)`（`.lst` 0x412843 的逐字落点）。
// ★ 唯一真源在这里（它原先与 POC 私有 opcode 共用一份头；POC 那条链路连同它的块边界探针已于
//   2026-12-09 一起删除，那个文件不再存在）。
inline constexpr std::uint32_t kPluginOpcodeTableOffset = 0x000A509Cu;

// `cmd=0` 的 `style` 位（设计 §2.4）：其它位保留、非 0 ⇒ 作者错误（整条静默 no-op）。
// ★ **唯一定义在这里**（原先私有在 `plugin_script_opcode.cpp`）：shim 与 pure 守卫共用一份真源。
inline constexpr std::uint32_t kStyleBold = 1u << 0;      // Std face 无粗体档 ⇒ 对 Std 无视觉效果
inline constexpr std::uint32_t kStyleAmayuiCn = 1u << 1;  // 置 1 ⇒ CP932 + FontFace::Host；置 0 ⇒ UTF-8 + Std
inline constexpr std::uint32_t kStyleMask = kStyleBold | kStyleAmayuiCn;

// `cmd=0` 的 face 选择（设计 §2.4）：**bit1 决定编码 + face**；
// Std 可用性**只影响 bit1=0 的行**（缺 Std 才退回 Host）。bit0（bold）不换 face。
// ★ 纯函数（只依赖 `<cstdint>` + `host/font_face.h`）⇒ pure 档 CTest 可直接调，红/绿机械可判。
inline constexpr FontFace fontFaceForStyle(std::uint32_t style, bool std_available) noexcept {
    if ((style & kStyleAmayuiCn) != 0u) return FontFace::Host;
    return std_available ? FontFace::Std : FontFace::Host;
}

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

// ★ **生成物调用的唯一入口**（`extern "C"` 名字见 `gen/lift_gen_emit.cpp` 的 `declare`）：
//   `lift-gen` 在 `core/plugin_opcode_ea.h` 的 `kPluginOpcodeInitEa`（`0x4BB412`）块入口注入**一条**
//   `call void @lift_plugin_opcode_init(ptr %cpu)`。运行期**只执行一次**（内部 latch；第二次直接返回）。
//   失败面：`NoStub` / `NoEngine` / `BadTable` / 回读不一致一律经 `reportHostError` 打一次（⛔ 不静默）；
//   成功时 trace 行带 `old=`（装前那一格的值，正常应 == `kPluginOpcodeDefaultHandlerEa`）。
extern "C" void lift_plugin_opcode_init(void* cpu);

}  // namespace lift
