// emulator-lift · 插件私有脚本 opcode `0x3F2` 的**表项安装器** pure 守卫（顶层无条件注册 ⇒ pure 档）
//
// 判据（红了意味着什么）——设计 `.tmp/plugin-profile/design-opcode-probe.md` §4.2 的五条：
//   ① 桩 EA 没发号（`stub == 0`）⇒ `NoStub`（⛔ 不许把 0 写进 handler 表）；
//   ② 首次安装：`old == kPluginOpcodeDefaultHandlerEa`（构造器打底的 `0x418E30`）⇒ `wrote`、
//      回读 == 桩 EA、表项地址 **逐位等于** `engine + 0xA509C + 4*0x3F2`；
//   ③ 再调一次 ⇒ `wrote == false`（幂等：同一份 guest 内存上不会重复写）；
//   ④ **模拟引擎重填**（把那一格改回默认 handler / 改成任意值）再调 ⇒ `wrote == true`、
//      `old ==` 那个值、回读 == 桩 EA —— 这是"安装点必须落在 `sub_417800` 重填**之后**"的回归：
//      运行期只调一次，但安装器本身必须能处理"装前值不是桩 EA"的事实（并且把 `old` 交出来）；
//   ⑤ 表页未提交 / 表项地址溢出 ⇒ `BadTable`；`Engine == 0` ⇒ `NoEngine`（失败面**不许静默**：
//      调用方 `lift_plugin_opcode_init` 见到非 Ok 必须报一次宿主错误）。
// ★ 夹具 = 纯 `GuestMemory`（`reserve()` + `commitZeroed()`；⛔ 不读游戏 / LFS / 不装配 CPU）。
//   安装器是纯函数（⛔ 无宿主静态状态）⇒ 每条用例用同一份内存、按需重写那一格。
#include <cstdint>

#include "check.h"
#include "core/memory.h"
#include "core/plugin_opcode_ea.h"
#include "plugin/plugin_script_opcode.h"
#include "plugin/plugin_script_opcode_install.h"

namespace {

using lift::GuestMemory;
using lift::PluginOpcodeInstallResult;
using lift::PluginOpcodeInstallStatus;

constexpr std::uint32_t kBase = 0x00480000u;
constexpr std::uint32_t kBaseSize = 0x00100000u;
constexpr std::uint32_t kEngine = kBase;

// 表项地址必须逐位等于 `engine + 0xA509C + 4*0x3F2`（⛔ 不从被测函数反推）。
constexpr std::uint32_t kTableEa = kEngine + 0x000A509Cu + 4u * lift::kPluginScriptOpcode;
constexpr std::uint32_t kStub = 0x7FFEF004u;  // 夹具桩 EA（合成；`addRuntime` 发号形状 = 页 + 槽*4）

bool makeMemory(GuestMemory& mem) {
    if (!mem.reserve()) return false;
    return mem.commitZeroed(kBase, kBaseSize, lift::RegionKind::Heap, "fake-plugin-opcode-install");
}

void put32(GuestMemory& mem, std::uint32_t ea, std::uint32_t v) { mem.wr32(ea, v); }

}  // namespace

int main() {
    // ★ EA 锚的自洽（换 PE / 改错常量——比如把 resume 算成 `+4`——这里先红）。
    LIFT_CHECK_EQ_U32(lift::aot::kPluginOpcodeInitEa,
                      lift::aot::kPluginOpcodeResetCallEa + 5u);  // `call rel32` = 5 字节
    LIFT_CHECK_EQ_U32(lift::aot::kPluginOpcodeDefaultHandlerEa, 0x00418E30u);

    GuestMemory mem;
    if (!makeMemory(mem)) {
        std::fprintf(stderr, "FAIL [plugin-script-opcode-install] 夹具 GuestMemory 装配失败\n");
        return 1;
    }

    // ① 桩 EA 没发号 ⇒ NoStub（⛔ 不写 0 进表）。
    {
        lift_test::g_current_case = "no-stub";
        put32(mem, kTableEa, lift::aot::kPluginOpcodeDefaultHandlerEa);
        const PluginOpcodeInstallResult r = lift::installScriptOpcodeEntry(mem, kEngine, 0u);
        LIFT_CHECK(r.status == PluginOpcodeInstallStatus::NoStub);
        LIFT_CHECK(!r.wrote);
        LIFT_CHECK_MEM_U32(mem, kTableEa, lift::aot::kPluginOpcodeDefaultHandlerEa);  // 一个字节都没动
    }

    // ② 首次安装：old = 默认 handler ⇒ 写 + 回读 == 桩 EA。
    {
        lift_test::g_current_case = "first-install";
        mem.wr32(kTableEa, lift::aot::kPluginOpcodeDefaultHandlerEa);
        const PluginOpcodeInstallResult r = lift::installScriptOpcodeEntry(mem, kEngine, kStub);
        LIFT_CHECK(r.status == PluginOpcodeInstallStatus::Ok);
        LIFT_CHECK(r.wrote);
        LIFT_CHECK_EQ_U32(r.engine, kEngine);
        LIFT_CHECK_EQ_U32(r.table, kTableEa);
        LIFT_CHECK_EQ_U32(r.old, lift::aot::kPluginOpcodeDefaultHandlerEa);
        LIFT_CHECK_MEM_U32(mem, kTableEa, kStub);
    }

    // ③ 再调一次 ⇒ 幂等（wrote == false，old == 已是桩 EA）。
    {
        lift_test::g_current_case = "idempotent";
        const PluginOpcodeInstallResult r = lift::installScriptOpcodeEntry(mem, kEngine, kStub);
        LIFT_CHECK(r.status == PluginOpcodeInstallStatus::Ok);
        LIFT_CHECK(!r.wrote);
        LIFT_CHECK_EQ_U32(r.old, kStub);
        LIFT_CHECK_MEM_U32(mem, kTableEa, kStub);
    }

    // ④ 模拟引擎重填 ⇒ 必须重写，并把"装前值"交出来。
    //    4a：重填回默认 handler（`sub_417800` 的真实形状）。
    {
        lift_test::g_current_case = "refill-default";
        mem.wr32(kTableEa, lift::aot::kPluginOpcodeDefaultHandlerEa);
        const PluginOpcodeInstallResult r = lift::installScriptOpcodeEntry(mem, kEngine, kStub);
        LIFT_CHECK(r.status == PluginOpcodeInstallStatus::Ok);
        LIFT_CHECK(r.wrote);
        LIFT_CHECK_EQ_U32(r.old, lift::aot::kPluginOpcodeDefaultHandlerEa);
        LIFT_CHECK_MEM_U32(mem, kTableEa, kStub);
    }
    //    4b：重填成任意别的 handler（不是默认值也必须重写，且 old 照实回填）。
    {
        lift_test::g_current_case = "refill-other";
        constexpr std::uint32_t kOther = 0x00420000u;
        mem.wr32(kTableEa, kOther);
        const PluginOpcodeInstallResult r = lift::installScriptOpcodeEntry(mem, kEngine, kStub);
        LIFT_CHECK(r.status == PluginOpcodeInstallStatus::Ok);
        LIFT_CHECK(r.wrote);
        LIFT_CHECK_EQ_U32(r.old, kOther);
        LIFT_CHECK_MEM_U32(mem, kTableEa, kStub);
    }

    // ⑤ 失败面：表页未提交 / 表项地址溢出 / Engine 还没发布。
    {
        lift_test::g_current_case = "uncommitted-table";
        // `0x00300000` 的 表项 = `0x003A6064`，落在夹具提交的 `[0x00480000, 0x00580000)` **之外**
        // ⇒ 表项不可读 ⇒ BadTable（⛔ 不猜一个地址硬写）。
        constexpr std::uint32_t kColdEngine = 0x00300000u;
        const PluginOpcodeInstallResult r = lift::installScriptOpcodeEntry(mem, kColdEngine, kStub);
        LIFT_CHECK(r.status == PluginOpcodeInstallStatus::BadTable);
        LIFT_CHECK(!r.wrote);
        LIFT_CHECK_EQ_U32(r.table, kColdEngine + 0x000A509Cu + 4u * lift::kPluginScriptOpcode);
    }
    {
        lift_test::g_current_case = "table-overflow";
        // `0xFFFF0000 + 0xA509C + 0xFC8 > 0xFFFFFFFF` ⇒ 64 位算完判溢出（⛔ 不许回绕）。
        const PluginOpcodeInstallResult r = lift::installScriptOpcodeEntry(mem, 0xFFFF0000u, kStub);
        LIFT_CHECK(r.status == PluginOpcodeInstallStatus::BadTable);
        LIFT_CHECK(!r.wrote);
    }
    {
        lift_test::g_current_case = "no-engine";
        const PluginOpcodeInstallResult r = lift::installScriptOpcodeEntry(mem, 0u, kStub);
        LIFT_CHECK(r.status == PluginOpcodeInstallStatus::NoEngine);
        LIFT_CHECK(!r.wrote);
    }

    // 失败面的名字是日志契约（`reportHostError` 打的就是它）。
    LIFT_CHECK(std::strcmp(lift::pluginOpcodeInstallStatusName(PluginOpcodeInstallStatus::NoStub), "no-stub") == 0);
    LIFT_CHECK(std::strcmp(lift::pluginOpcodeInstallStatusName(PluginOpcodeInstallStatus::BadTable),
                           "bad-handler-table") == 0);

    return lift_test::finish("plugin-script-opcode-install");
}
