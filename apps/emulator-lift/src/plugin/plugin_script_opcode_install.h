// emulator-lift · 插件私有脚本 opcode `0x3F2` 的 **handler 表项安装器**（纯函数；⛔ 无运行期状态）
//
// ★ 全链路（唯一真源 = `docs/03-emulator/utf8-text-bridge-design.md`）：
//     scriptlet payload 的 `0x3F2` → 引擎 handler 表 `Engine+0xA509C+4*0x3F2` 被换成 `addRuntime`
//     发号的桩 EA → AOT trampoline 把它当普通 shim 调进来 → `plugin/plugin_script_opcode.cpp` 解析 cmd。
//
// ★ 本文件只做**一格表项的写入**（算地址 → 已提交？→ 读旧值 → 相等即幂等 → 写 + 回读）：
//   · 为什么要单独一个 TU：**消费者只有两个** —— 运行期的一次性安装入口
//     （`lift_plugin_opcode_init`）与 `tests/plugin_script_opcode_install.cpp`。把"写一格 guest dword"
//     与"宿主字体 / 纹理 / 操作数解析"放在同一个 TU 里，测试就得链整条 plugin 运行时。
//   · ⛔ 不在这里读 Engine 单例、⛔ 不管"装一次"的 latch（那是调用方的判据）：
//     `engine` 与 `stub_ea` 都是入参 ⇒ 本函数可被重复调，行为只由 guest 内存的当前值决定
//     （"被引擎重填 ⇒ 再装回去"因此是**同一段代码**，不是第二条路径）。
//
// ★ 写失败面**不许静默**：`status != Ok` 时调用方（`lift_plugin_opcode_init`）必须报一次宿主错误。
//   本函数自己只返回事实（`status / engine / table / old / wrote`），⛔ 不打印 —— 这样测试可以
//   逐条断言"为什么失败"，而运行期只有一处负责出声。
#pragma once

#include <cstdint>

namespace lift {

class GuestMemory;

enum class PluginOpcodeInstallStatus : int {
    Ok = 0,
    NoStub,         // `addRuntime` 没发号（桩页未配置 / 槽位耗尽）⇒ 无从安装
    NoEngine,       // `Engine` 单例还没发布（boot 早期 / 退出后）⇒ 装不了
    BadTable,       // 表项地址溢出 / 表页未提交 ⇒ 不许猜
    WriteMismatch,  // 写入后回读不一致（guest 内存坏了 / 页只读）
};

const char* pluginOpcodeInstallStatusName(PluginOpcodeInstallStatus status);

struct PluginOpcodeInstallResult {
    PluginOpcodeInstallStatus status = PluginOpcodeInstallStatus::Ok;
    std::uint32_t engine = 0;  // 入参回显（诊断用）
    std::uint32_t table = 0;   // `engine + kPluginOpcodeTableOffset + 4*kPluginScriptOpcode`（BadTable 之前可能为 0）
    std::uint32_t old = 0;     // 装前那一格的值（**证据**：正常情况下 == `kPluginOpcodeDefaultHandlerEa`）
    bool wrote = false;        // 本次是否真的写了（`false` = 已经是桩 EA ⇒ 幂等）
};

// 把 `Engine + kPluginOpcodeTableOffset + 4*kPluginScriptOpcode` 这一格写成 `stub_ea`。
// ★ 纯函数：同一份 guest 内存 + 同一组入参 ⇒ 同一结果；⛔ 不读宿主静态状态。
PluginOpcodeInstallResult installScriptOpcodeEntry(GuestMemory& mem, std::uint32_t engine,
                                                   std::uint32_t stub_ea);

}  // namespace lift
