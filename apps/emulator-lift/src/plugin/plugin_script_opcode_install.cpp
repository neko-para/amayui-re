// emulator-lift · 插件私有脚本 opcode `0x3F2` 的 handler 表项安装器 —— 实现
//
// 判据与边界见 `plugin/plugin_script_opcode_install.h` 的头注（⛔ 不在这里复述）。
// ★ 依赖面**只有** `core/memory.h` + 两个常量头：安装器不认识字体 / 纹理 / 操作数 / shim。
#include "plugin/plugin_script_opcode_install.h"

#include <cstdint>

#include "core/memory.h"             // GuestMemory::committed / rd32 / wr32（唯一依赖）
#include "plugin/plugin_script_opcode.h"  // kPluginScriptOpcode / kPluginOpcodeTableOffset（唯一真源）

namespace lift {

const char* pluginOpcodeInstallStatusName(PluginOpcodeInstallStatus status) {
    switch (status) {
        case PluginOpcodeInstallStatus::Ok: return "ok";
        case PluginOpcodeInstallStatus::NoStub: return "no-stub";
        case PluginOpcodeInstallStatus::NoEngine: return "no-engine";
        case PluginOpcodeInstallStatus::BadTable: return "bad-handler-table";
        case PluginOpcodeInstallStatus::WriteMismatch: return "write-mismatch";
    }
    return "?";
}

PluginOpcodeInstallResult installScriptOpcodeEntry(GuestMemory& mem, std::uint32_t engine,
                                                   std::uint32_t stub_ea) {
    PluginOpcodeInstallResult out;
    out.engine = engine;
    // ① 桩 EA 是 `ShimRegistry::addRuntime` 发号的（⛔ 不写字面量，AGENTS §12.8 第 2 条）：
    //    0 = 还没发号 ⇒ 装上去只会把 0 写进表（guest 派发到 0 页）⇒ 直接拒绝。
    if (stub_ea == 0) {
        out.status = PluginOpcodeInstallStatus::NoStub;
        return out;
    }
    // ② Engine 单例还没发布（`0x4BAA3A` 之前）⇒ 地址无意义。
    if (engine == 0) {
        out.status = PluginOpcodeInstallStatus::NoEngine;
        return out;
    }
    // ③ 表项地址按 **64 位**算再判溢出（`Engine` 是 guest u32；`4*opcode + 偏移` 不许静默回绕）。
    const std::uint64_t table64 =
        static_cast<std::uint64_t>(engine) + kPluginOpcodeTableOffset + 4ull * kPluginScriptOpcode;
    if (table64 > 0xFFFFFFFFull) {
        out.status = PluginOpcodeInstallStatus::BadTable;
        return out;
    }
    out.table = static_cast<std::uint32_t>(table64);
    // ④ 表页必须已提交：未提交 ⇒ 不猜（写进去 = 静默落到别处 / 宿主 fault）。
    if (!mem.committed(out.table, 4u)) {
        out.status = PluginOpcodeInstallStatus::BadTable;
        return out;
    }
    // ⑤ 幂等：已经是桩 EA ⇒ 不写（`old` 照样回填 ⇒ 调用方拿到"装前值"的完整事实）。
    out.old = mem.rd32(out.table);
    if (out.old == stub_ea) {
        out.status = PluginOpcodeInstallStatus::Ok;
        out.wrote = false;
        return out;
    }
    // ⑥ 写 + 回读核对（回读不一致 = 宿主内存层故障 ⇒ 响亮失败，⛔ 不当成功）。
    mem.wr32(out.table, stub_ea);
    if (mem.rd32(out.table) != stub_ea) {
        out.status = PluginOpcodeInstallStatus::WriteMismatch;
        return out;
    }
    out.status = PluginOpcodeInstallStatus::Ok;
    out.wrote = true;
    return out;
}

}  // namespace lift
